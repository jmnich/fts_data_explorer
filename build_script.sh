#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

error() { echo -e "\033[31m[ERROR]\033[0m $*" >&2; }
warn()  { echo -e "\033[33m[WARN]\033[0m  $*" >&2; }
info()  { echo -e "\033[36m[INFO]\033[0m  $*"; }
ok()    { echo -e "\033[32m[OK]\033[0m    $*"; }

# ── Version helpers ─────────────────────────────────────────────────────────
VERSION_FILE="${PROJECT_DIR}/VERSION"

read_version() {
    local file="$1"
    if [[ ! -f "$file" ]]; then
        echo "0 0 0"
        return
    fi
    local raw
    raw=$(head -n 1 "$file" | tr -d '[:space:]')
    IFS='.' read -r yy mm minor <<< "$raw"
    echo "${yy:-0} ${mm:-0} ${minor:-0}"
}

write_version() {
    local yy="$1" mm="$2" minor="$3"
    echo "${yy}.${mm}.${minor}" > "$VERSION_FILE"
    ok "VERSION → ${yy}.${mm}.${minor}"
}

generate_version_header() {
    local version_string="$1" is_release="$2"
    sed "s|@APP_VERSION_VALUE@|${version_string}|g; s|@APP_IS_RELEASE_VALUE@|${is_release}|g" \
        "${PROJECT_DIR}/version.h.in" > "${PROJECT_DIR}/version.h"
}

do_build() {
    local preset="$1" build_dir="$2" binary_name="$3"

    # Clean
    if [[ $CLEAN -eq 1 ]] && [[ -d "$build_dir" ]]; then
        info "Removing ${build_dir} ..."
        rm -rf "$build_dir"
    fi

    # Configure (only when needed — cmake re-runs itself if CMakeLists.txt changes)
    if [[ ! -d "$build_dir" ]] || [[ ! -f "${build_dir}/CMakeCache.txt" ]]; then
        info "Configuring (preset: ${preset}) ..."
        cmake --preset "$preset"
    else
        info "Build tree exists, skipping configure."
    fi

    # Build
    info "Building (${JOBS} jobs) ..."
    cmake --build --preset "$preset" -j "$JOBS"

    ok "Binary: ${build_dir}/${binary_name}"
}

# ── Linux baseline audit ────────────────────────────────────────────────────
# Release binaries must run on the oldest supported distro (Ubuntu 22.04 /
# Mint 21: glibc 2.35, libstdc++ GLIBCXX_3.4.29 / CXXABI_1.3.13 — the original
# 22.04 GCC 11 runtime). Builds happen on a rolling distro where newer symbol
# versions creep in through dependencies (26.12.0 broke on Mint this way) —
# catch them here instead of on user machines. Hard fail on releases, warning
# on dev builds.
GLIBC_FLOOR="GLIBC_2.35"
GLIBCXX_FLOOR="GLIBCXX_3.4.29"
CXXABI_FLOOR="CXXABI_1.3.13"
NEEDED_ALLOWLIST="libOpenGL.so.0 libGLX.so.0 libGLU.so.1 libGL.so.1 libX11.so.6 libm.so.6 libstdc++.so.6 libgcc_s.so.1 libc.so.6 libGLdispatch.so.0 libxcb.so.1 libXau.so.6 libXdmcp.so.6"

version_gt() {
    # true when $1 is a strictly newer version than $2
    [[ "$1" != "$2" && "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -n1)" == "$1" ]]
}

audit_linux_binary() {
    local bin="$1"
    local problems=()
    local ver soname ossl_refs

    # Sanity: a missing/unreadable binary must never pass silently — the
    # loops below read through process substitutions whose failures are
    # invisible to set -e.
    if [[ ! -f "$bin" ]]; then
        problems+=("binary not found: $bin")
    elif ! objdump -T "$bin" >/dev/null 2>&1 || ! objdump -p "$bin" >/dev/null 2>&1; then
        problems+=("objdump cannot read $bin")
    elif objdump -T "$bin" 2>/dev/null | grep "GLIBC_PRIVATE" >/dev/null; then
        # Private ABI is not stable across glibc versions; the versioned
        # patterns below cannot see it. Drain the full stream: grep -q can
        # close the pipe early and pipefail would hide a successful match.
        problems+=("references GLIBC_PRIVATE symbols (unstable across glibc versions)")
    fi

    while IFS= read -r ver; do
        [[ -z "$ver" ]] && continue
        version_gt "$ver" "$GLIBC_FLOOR" && problems+=("requires $ver (floor $GLIBC_FLOOR)")
     done < <(objdump -T "$bin" 2>/dev/null | grep '\*UND\*' | grep -oP 'GLIBC_[0-9.]+' | sort -u)

    while IFS= read -r ver; do
        [[ -z "$ver" ]] && continue
        version_gt "$ver" "$GLIBCXX_FLOOR" && problems+=("requires $ver (floor $GLIBCXX_FLOOR)")
     done < <(objdump -T "$bin" 2>/dev/null | grep '\*UND\*' | grep -oP 'GLIBCXX_[0-9.]+' | sort -u)

    while IFS= read -r ver; do
        [[ -z "$ver" ]] && continue
        version_gt "$ver" "$CXXABI_FLOOR" && problems+=("requires $ver (floor $CXXABI_FLOOR)")
     done < <(objdump -T "$bin" 2>/dev/null | grep '\*UND\*' | grep -oP 'CXXABI_[0-9.]+' | sort -u)

    # OpenSSL is linked statically — no versioned OPENSSL_* refs may remain.
     ossl_refs=$(objdump -T "$bin" 2>/dev/null | grep '\*UND\*' | grep -oP 'OPENSSL_[0-9.]+' | sort -u | tr '\n' ' ' || true)
    [[ -n "${ossl_refs// /}" ]] && problems+=("versioned OpenSSL refs present (static link expected): $ossl_refs")

    while IFS= read -r soname; do
        [[ -z "$soname" ]] && continue
        [[ " $NEEDED_ALLOWLIST " != *" $soname "* ]] && problems+=("unexpected NEEDED $soname")
     done < <(objdump -p "$bin" 2>/dev/null | awk '/NEEDED/{print $2}')

    if [[ ${#problems[@]} -gt 0 ]]; then
        echo
        error "Baseline audit failed for ${bin}:"
        for p in "${problems[@]}"; do error "  - $p"; done
        if [[ $IS_RELEASE -eq 1 ]]; then
            error "Release aborted. Add a glibc_compat.cpp wrap or fix the dependency."
            exit 1
        fi
        warn "Dev build continues — fix before releasing."
    else
        ok "Baseline audit passed (floor ${GLIBC_FLOOR#GLIBC_}, no extra sonames)."
    fi
}

# ── Help ────────────────────────────────────────────────────────────────────
show_help() {
    cat <<'EOF'
Usage: build_script.sh [options]

Options:
  -r, --release   Create a release build (bumps version, builds Linux + Windows)
  -c, --clean     Remove build directory before building
  -d, --debug     Build with Debug config (default: Release)
  -w, --windows   Cross-compile for Windows (MinGW) — dev build only
  -j N            Use N parallel jobs (default: nproc)
  -h, --help      Show this help
EOF
    exit 0
}

# ── Parse flags ─────────────────────────────────────────────────────────────
CLEAN=0
BUILD_TYPE="Release"
TARGET="linux"
IS_RELEASE=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        -r|--release)          IS_RELEASE=1; TARGET="linux"; shift ;;
        -c|--clean|--rebuild)  CLEAN=1; shift ;;
        -d|--debug)            BUILD_TYPE="Debug"; shift ;;
        -w|--windows)          TARGET="windows"; shift ;;
        -j)                    JOBS="$2"; shift 2 ;;
        -h|--help)             show_help ;;
        *)                     error "Unknown option: $1"; show_help ;;
    esac
done

# ── Version computation ─────────────────────────────────────────────────────
read -r stored_yy stored_mm stored_minor <<< "$(read_version "$VERSION_FILE")"

if [[ $IS_RELEASE -eq 1 ]]; then
    current_yy=$(date +%y)
    current_mm=$(date +%m)
    # Force base-10: zero-padded month/day strings ("08") would otherwise be
    # parsed as octal by bash arithmetic and fail in -eq / printf.
    current_yy=$((10#${current_yy}))
    current_mm=$((10#${current_mm}))

    if [[ "${current_yy}" -eq "${stored_yy}" && "${current_mm}" -eq "${stored_mm}" ]]; then
        new_minor=$(( stored_minor + 1 ))
    else
        new_minor=0
    fi

    printf -v version_yy   "%02d" "${current_yy}"
    printf -v version_mm   "%02d" "${current_mm}"
    printf -v version_minor "%d"  "${new_minor}"

    VERSION_STRING="${version_yy}.${version_mm}.${version_minor}"
else
    VERSION_STRING="${stored_yy}.${stored_mm}.${stored_minor} (dev)"
fi

# ── Generate version header ─────────────────────────────────────────────────
generate_version_header "${VERSION_STRING}" "${IS_RELEASE}"
ok "version = ${VERSION_STRING}"

# ── Dependency checks ───────────────────────────────────────────────────────
info "Checking required tools ..."

MISSING=()
check_cmd() {
    if command -v "$1" &>/dev/null; then
        return 0
    fi
    MISSING+=("$1")
    return 1
}

check_cmd cmake    || true
check_cmd g++      || check_cmd clang++ || true
check_cmd make     || true
check_cmd perl     || true   # OpenSSL's Configure requires perl
if [[ $TARGET != "windows" ]]; then
    check_cmd objdump  || true   # baseline audit (Linux builds only)
fi

if [[ $TARGET == "windows" ]]; then
    check_cmd x86_64-w64-mingw32-g++ || true
elif [[ $IS_RELEASE -eq 1 ]]; then
    check_cmd x86_64-w64-mingw32-g++ || warn "MinGW not found — Windows artifact will be skipped."
fi
if [[ $TARGET != "windows" ]] && [[ $IS_RELEASE -eq 0 ]]; then
    check_cmd pkg-config || true
fi

if [[ ${#MISSING[@]} -gt 0 ]]; then
    error "Missing: ${MISSING[*]}"
    exit 1
fi
ok "All required tools present."

# ── Build ───────────────────────────────────────────────────────────────────

if [[ $IS_RELEASE -eq 1 ]]; then
    # ── Release: Linux + Windows sequential ─────────────────────────────────
    LINUX_PRESET="linux-release"
    LINUX_BUILD_DIR="${PROJECT_DIR}/build/linux-release"
    LINUX_BINARY="fts_data_explorer"

    do_build "$LINUX_PRESET" "$LINUX_BUILD_DIR" "$LINUX_BINARY"
    audit_linux_binary "${LINUX_BUILD_DIR}/${LINUX_BINARY}"

    RELEASE_DIR="${PROJECT_DIR}/build/release_artifacts"
    mkdir -p "$RELEASE_DIR"
    RELEASE_ARTIFACTS=()
    cp "${LINUX_BUILD_DIR}/${LINUX_BINARY}" "${RELEASE_DIR}/${LINUX_BINARY}"
    ok "Release artifact: ${RELEASE_DIR}/${LINUX_BINARY}"
    ( cd "$RELEASE_DIR" && sha256sum "${LINUX_BINARY}" > "${LINUX_BINARY}.sha256" )
    ok "Checksum: ${RELEASE_DIR}/${LINUX_BINARY}.sha256"
    RELEASE_ARTIFACTS+=("${LINUX_BINARY}" "${LINUX_BINARY}.sha256")

    # Windows cross-compile
    if command -v x86_64-w64-mingw32-g++ &>/dev/null; then
        WIN_PRESET="windows-mingw"
        WIN_BUILD_DIR="${PROJECT_DIR}/build/windows-mingw"
        WIN_BINARY="fts_data_explorer.exe"

        do_build "$WIN_PRESET" "$WIN_BUILD_DIR" "$WIN_BINARY"

        cp "${WIN_BUILD_DIR}/${WIN_BINARY}" "${RELEASE_DIR}/${WIN_BINARY}"
        ok "Release artifact: ${RELEASE_DIR}/${WIN_BINARY}"
        ( cd "$RELEASE_DIR" && sha256sum "${WIN_BINARY}" > "${WIN_BINARY}.sha256" )
        ok "Checksum: ${RELEASE_DIR}/${WIN_BINARY}.sha256"
        RELEASE_ARTIFACTS+=("${WIN_BINARY}" "${WIN_BINARY}.sha256")
    else
        warn "MinGW not found — skipping Windows build."
    fi

    write_version "${version_yy}" "${version_mm}" "${version_minor}"

    # ── RELEASE CHECKLIST (manual upload — this script never publishes) ──────
    # The in-app updater REFUSES the whole update check unless both the platform
    # binary and its .sha256 asset exist on the GitHub release
    # (updater/updater_service.cpp parseReleaseJson) — one forgotten upload
    # silently disables updates for every installed copy.
    echo
    warn "===================== RELEASE CHECKLIST ====================="
    warn "Upload ALL of these artifacts to the GitHub release 'v.${VERSION_STRING}':"
    for artifact in "${RELEASE_ARTIFACTS[@]}"; do
        warn "  [ ] ${artifact}"
    done
    warn "Location: ${RELEASE_DIR}"
    warn "Each binary needs its .sha256 sidecar on the release, otherwise the"
    warn "in-app updater skips the update check for every installed copy."
    warn "============================================================="
    echo

elif [[ "$TARGET" == "windows" ]]; then
    # ── Standalone Windows dev build ────────────────────────────────────────
    PRESET="windows-mingw"
    BUILD_DIR="${PROJECT_DIR}/build/windows-mingw"
    BINARY_NAME="fts_data_explorer.exe"
    do_build "$PRESET" "$BUILD_DIR" "$BINARY_NAME"

else
    # ── Linux dev build ─────────────────────────────────────────────────────
    if [[ "$BUILD_TYPE" == "Debug" ]]; then
        PRESET="linux-debug"
        BUILD_DIR="${PROJECT_DIR}/build/linux-debug"
    else
        PRESET="linux-release"
        BUILD_DIR="${PROJECT_DIR}/build/linux-release"
    fi
    BINARY_NAME="fts_data_explorer"
    do_build "$PRESET" "$BUILD_DIR" "$BINARY_NAME"
    audit_linux_binary "${BUILD_DIR}/${BINARY_NAME}"
fi
