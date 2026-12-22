cmake_minimum_required(VERSION 3.18)  # FetchContent 3.14+; HDF5 1.14.3 requires 3.18
project(fts_data_explorer)

# -- Version header fallback ---------------------------------------------------
# If build_script.sh hasn't generated version.h yet, create a dev fallback
# from the VERSION file so bare 'cmake' invocations still work.
set(VERSION_FILE "${CMAKE_SOURCE_DIR}/VERSION")
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/version.h")
    if(EXISTS "${VERSION_FILE}")
        file(READ "${VERSION_FILE}" RAW_VERSION)
        string(STRIP "${RAW_VERSION}" RAW_VERSION)
    else()
        set(RAW_VERSION "0.0.0")
    endif()
    file(WRITE "${CMAKE_SOURCE_DIR}/version.h"
        "#pragma once\n"
        "#define APP_VERSION \"${RAW_VERSION} (dev)\"\n"
        "#define APP_IS_RELEASE 0\n")
    message(STATUS "Generated fallback version.h: ${RAW_VERSION} (dev)")
endif()

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# GLIBC compat wrappers — these --wrap flags redirect calls to new GLIBC symbol
# versions to our wrappers in glibc_compat.cpp that use GLIBC_2.2.5 compatible versions
set(GLIBCOMPAT_WRAP
    -Wl,--wrap,__libc_start_main
    -Wl,--wrap,sqrtf
    -Wl,--wrap,acosf
    -Wl,--wrap,atan2f
    -Wl,--wrap,fmodf
    -Wl,--wrap,exp
    -Wl,--wrap,log
    -Wl,--wrap,log2
    -Wl,--wrap,pow
    -Wl,--wrap,logf
    -Wl,--wrap,powf
    -Wl,--wrap,pthread_key_create
    -Wl,--wrap,pthread_key_delete
    -Wl,--wrap,pthread_getspecific
    -Wl,--wrap,pthread_setspecific
    -Wl,--wrap,pthread_once
    -Wl,--wrap,dlopen
    -Wl,--wrap,dlsym
    -Wl,--wrap,dlclose
    # Safety net for C23 functions from dependencies
    -Wl,--wrap,__isoc23_sscanf
    -Wl,--wrap,__isoc23_strtoul
    -Wl,--wrap,__isoc23_strtol
    -Wl,--wrap,__isoc23_strtoll
    -Wl,--wrap,__isoc23_strtoull
    # Re-versioned math (GLIBC_2.44) and C++ runtime (GLIBCXX_3.4.32/CXXABI_1.3.15)
    # that would raise the minimum glibc/libstdc++ above Ubuntu 22.04
    -Wl,--wrap,cosh
    -Wl,--wrap,sinh
    -Wl,--wrap,__cxa_call_terminate
)

# Download and include Dear ImGui
include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.93.0-docking
)
FetchContent_MakeAvailable(imgui)

# Download and include ImPlot for scientific plotting
FetchContent_Declare(
    implot
    GIT_REPOSITORY https://github.com/epezent/implot.git
    GIT_TAG 851cdbdd60d1dfb64c23e987969694de0f547a6b
)
FetchContent_MakeAvailable(implot)

# Download and include ImPlot3D for 3D plotting
FetchContent_Declare(
    implot3d
    GIT_REPOSITORY https://github.com/brenocq/implot3d.git
    GIT_TAG 7913cf11684730119bd284fd8e7052d140e72f61
)
FetchContent_MakeAvailable(implot3d)

# Download tinyfiledialogs for cross-platform directory selection
FetchContent_Declare(
    tinyfiledialogs
    GIT_REPOSITORY https://github.com/native-toolkit/tinyfiledialogs.git
    GIT_TAG 2.9.3
)
FetchContent_MakeAvailable(tinyfiledialogs)

# Download nlohmann/json for headless mode config parsing
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)
FetchContent_MakeAvailable(nlohmann_json)

# Download and build HDF5 (static C library, no optional features).
# The pinned tag is hdf5-1_14_3 (the 'hdf5-1.14.3' spelling does not exist upstream).
# On MinGW the cross-configure must skip HDF5's try_run() probes (x86-64 safe values)
# and declare vasprintf via _GNU_SOURCE.
# HDF5 is unconditional — .h5 is the only runtime input.
set(HDF5_BUILD_SHARED_LIBS   OFF CACHE BOOL "Build HDF5 as static library")
set(HDF5_BUILD_STATIC_LIBS   ON  CACHE BOOL "Build HDF5 as static library")
set(HDF5_BUILD_CPP_LIB       OFF CACHE BOOL "Disable HDF5 C++ library")
set(HDF5_BUILD_HL_LIB        OFF CACHE BOOL "Disable HDF5 high-level library")
set(HDF5_BUILD_TOOLS         OFF CACHE BOOL "Disable HDF5 command-line tools")
set(HDF5_BUILD_EXAMPLES      OFF CACHE BOOL "Disable HDF5 examples")
set(BUILD_TESTING            OFF CACHE BOOL "Disable HDF5 tests")
set(HDF5_ENABLE_Z_LIB_SUPPORT  OFF CACHE BOOL "Disable zlib")
set(HDF5_ENABLE_SZIP_SUPPORT   OFF CACHE BOOL "Disable szip")
set(HDF5_ENABLE_THREADSAFE     OFF CACHE BOOL "Disable threadsafe (single-writer discipline)")

# HDF5's CMake reads the generic BUILD_SHARED_LIBS/BUILD_STATIC_LIBS vars and, if
# unset, defaults BUILD_SHARED_LIBS=ON which leaks into FFTW/GLFW configured later.
# Pin them first so everything stays static.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static libraries" FORCE)
set(BUILD_STATIC_LIBS ON  CACHE BOOL "Build static libraries" FORCE)

if(MINGW)
    # Cross-compile: replace HDF5's try_run() probes with x86-64 MinGW-safe results.
    # Both <var>_RUN and <var>_RUN__TRYRUN_OUTPUT must be set or CMake re-runs the probe.
    foreach(v IN ITEMS H5_LDOUBLE_TO_LONG_SPECIAL H5_LONG_TO_LDOUBLE_SPECIAL
                       H5_LDOUBLE_TO_LLONG_ACCURATE H5_LLONG_TO_LDOUBLE_CORRECT
                       H5_DISABLE_SOME_LDOUBLE_CONV HAVE_IOEO)
        set(${v}_RUN__TRYRUN_OUTPUT PLEASE_FILL_OUT-NOTFOUND CACHE STRING "cross-compile result")
    endforeach()
    set(H5_LDOUBLE_TO_LONG_SPECIAL_RUN   0 CACHE STRING "MinGW: no special ldouble conversion")
    set(H5_LONG_TO_LDOUBLE_SPECIAL_RUN   0 CACHE STRING "MinGW: no special ldouble conversion")
    set(H5_LDOUBLE_TO_LLONG_ACCURATE_RUN 1 CACHE STRING "MinGW: accurate ldouble<->llong")
    set(H5_LLONG_TO_LDOUBLE_CORRECT_RUN  1 CACHE STRING "MinGW: correct llong->ldouble")
    set(H5_DISABLE_SOME_LDOUBLE_CONV_RUN 0 CACHE STRING "MinGW: no power9 conversion bug")
    set(HAVE_IOEO_EXITCODE               0 CACHE STRING "InitOnceExecuteOnce works on Windows x64")
    # Declare vasprintf (H5_HAVE_VASPRINTF is detected at link time, but MinGW's
    # headers only declare it under _GNU_SOURCE).
    set(HDF5_SAVED_C_FLAGS "${CMAKE_C_FLAGS}")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -D_GNU_SOURCE")
endif()

FetchContent_Declare(
    hdf5
    GIT_REPOSITORY https://github.com/HDFGroup/hdf5.git
    GIT_TAG hdf5-1_14_3
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(hdf5)

if(MINGW)
    set(CMAKE_C_FLAGS "${HDF5_SAVED_C_FLAGS}")
endif()

add_subdirectory(hdf)  # fts_hdf static library

# HDF5 caches CMAKE_*_OUTPUT_DIRECTORY to its own build tree; restore the
# project dirs so fts_data_explorer keeps landing in ${CMAKE_BINARY_DIR}.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Executables dir" FORCE)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Libraries dir" FORCE)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Archives dir" FORCE)

# Add tinyfiledialogs source directly (matching imgui/implot pattern)
list(APPEND EXTRA_SOURCES
    ${tinyfiledialogs_SOURCE_DIR}/tinyfiledialogs.c
)

# Add ImGui core and backend source files to the executable
list(APPEND EXTRA_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${implot_SOURCE_DIR}/implot.cpp
    ${implot_SOURCE_DIR}/implot_items.cpp
    ${implot3d_SOURCE_DIR}/implot3d.cpp
    ${implot3d_SOURCE_DIR}/implot3d_items.cpp
)

# Configure FFTW to build static libraries
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build FFTW as static library")
set(BUILD_TESTS OFF CACHE BOOL "Disable FFTW tests")
set(ENABLE_THREADS ON CACHE BOOL "Enable pthread support in FFTW")

# Add FFTW subdirectory - build it as part of our project
add_subdirectory(fftw-3.3.10)

# Download and include GLFW
set(GLFW_USE_STATIC_LIBS ON CACHE BOOL "Use static GLFW libraries")
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "Build the GLFW example programs" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "Build the GLFW test programs"    FORCE)
FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.3.8
)
FetchContent_MakeAvailable(glfw)

# ── OpenSSL (static, from source; upstream has no CMake build) ──────────────
# Both presets link OpenSSL statically so release binaries carry no
# libssl/libcrypto soname and no OPENSSL_* symbol-version requirements.
# The 26.12.0 release broke on Linux Mint (glibc 2.39 / OpenSSL 3) because
# the rolling-distro build machine dragged in libssl.so.4 + OPENSSL_4.0.0
# through the system OpenSSL. Built at configure time (like the xxd asset
# headers below); skipped when both static libs already exist, so incremental
# configures stay fast. Bump OPENSSL_VERSION to rebuild.
set(OPENSSL_VERSION "3.5.10")
set(OPENSSL_TARBALL_SHA256 "809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03")
set(OPENSSL_SRC_DIR "${CMAKE_BINARY_DIR}/openssl-${OPENSSL_VERSION}")
set(OPENSSL_TARBALL "${CMAKE_BINARY_DIR}/openssl-${OPENSSL_VERSION}.tar.gz")

if(NOT EXISTS "${OPENSSL_SRC_DIR}/libssl.a" OR NOT EXISTS "${OPENSSL_SRC_DIR}/libcrypto.a")
    if(NOT EXISTS "${OPENSSL_TARBALL}")
        message(STATUS "Downloading OpenSSL ${OPENSSL_VERSION} ...")
        file(DOWNLOAD
            "https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VERSION}/openssl-${OPENSSL_VERSION}.tar.gz"
            "${OPENSSL_TARBALL}"
            SHOW_PROGRESS
        )
    endif()
    # Verify whenever the tarball exists: a partial download from an
    # interrupted configure must not be extracted silently. Delete on
    # mismatch so the next configure re-downloads.
    file(SHA256 "${OPENSSL_TARBALL}" _openssl_hash)
    if(NOT _openssl_hash STREQUAL OPENSSL_TARBALL_SHA256)
        file(REMOVE "${OPENSSL_TARBALL}")
        message(FATAL_ERROR "OpenSSL tarball SHA256 mismatch: ${_openssl_hash} (deleted; re-run to download again)")
    endif()
    # Re-extract whenever the libraries are missing: an interrupted extraction
    # can leave Configure present while later source files are absent.
    file(ARCHIVE_EXTRACT INPUT "${OPENSSL_TARBALL}" DESTINATION "${CMAKE_BINARY_DIR}")
    if(MINGW)
        # Cross-compile with the same MinGW prefix as the toolchain file.
        # CMake exports CC/CXX as absolute paths into execute_process, and
        # OpenSSL's Configure prepends the cross prefix to $CC — producing a
        # broken "x86_64-w64-mingw32-/usr/sbin/..." compiler path. Override
        # with plain names so the prefix yields x86_64-w64-mingw32-gcc etc.
        set(_openssl_configure_cmd
            "${CMAKE_COMMAND}" -E env CC=gcc CXX=g++
            "${OPENSSL_SRC_DIR}/Configure" mingw64
            --cross-compile-prefix=x86_64-w64-mingw32- no-shared no-tests)
    else()
        set(_openssl_configure_cmd
            "${OPENSSL_SRC_DIR}/Configure" no-shared no-tests)
    endif()
    include(ProcessorCount)
    ProcessorCount(_openssl_jobs)
    if(_openssl_jobs EQUAL 0)
        set(_openssl_jobs 4)
    endif()
    message(STATUS "Building static OpenSSL ${OPENSSL_VERSION} (${_openssl_jobs} jobs) ...")
    execute_process(
        COMMAND ${_openssl_configure_cmd}
        WORKING_DIRECTORY "${OPENSSL_SRC_DIR}"
        RESULT_VARIABLE _openssl_rc
    )
    if(NOT _openssl_rc EQUAL 0)
        message(FATAL_ERROR "OpenSSL Configure failed (is perl installed?)")
    endif()
    execute_process(
        COMMAND make -j${_openssl_jobs} build_libs
        WORKING_DIRECTORY "${OPENSSL_SRC_DIR}"
        RESULT_VARIABLE _openssl_rc
    )
    if(NOT _openssl_rc EQUAL 0 OR NOT EXISTS "${OPENSSL_SRC_DIR}/libssl.a"
       OR NOT EXISTS "${OPENSSL_SRC_DIR}/libcrypto.a")
        message(FATAL_ERROR "OpenSSL build failed")
    endif()
endif()

# Pre-seed FindOpenSSL so both this project and curl resolve the static
# archives. Pre-set cache vars also bypass the MinGW toolchain's
# find-root-path restrictions, so one mechanism serves both presets.
set(OPENSSL_ROOT_DIR "${OPENSSL_SRC_DIR}" CACHE PATH "" FORCE)
set(OPENSSL_INCLUDE_DIR "${OPENSSL_SRC_DIR}/include" CACHE PATH "" FORCE)
set(OPENSSL_SSL_LIBRARY "${OPENSSL_SRC_DIR}/libssl.a" CACHE FILEPATH "" FORCE)
set(OPENSSL_CRYPTO_LIBRARY "${OPENSSL_SRC_DIR}/libcrypto.a" CACHE FILEPATH "" FORCE)
set(OPENSSL_USE_STATIC_LIBS ON CACHE BOOL "" FORCE)
# FindOpenSSL merges pkg-config's Libs.private into the imported targets when
# static linking is requested. Make pkg-config resolve to OUR OpenSSL .pc
# files — otherwise it picks the build machine's system OpenSSL, whose private
# deps (zlib/brotli/zstd on rolling distros) leak onto the link line as
# NEEDED entries. Our .pc files are generated by Configure into OPENSSL_SRC_DIR.
if(EXISTS "${OPENSSL_SRC_DIR}/libcrypto.pc")
    if(DEFINED ENV{PKG_CONFIG_PATH} AND NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
        set(ENV{PKG_CONFIG_PATH} "${OPENSSL_SRC_DIR}:$ENV{PKG_CONFIG_PATH}")
    else()
        set(ENV{PKG_CONFIG_PATH} "${OPENSSL_SRC_DIR}")
    endif()
    # pkg_check_modules caches its results in the CMake cache; a previous
    # configure may have resolved "openssl" to the build machine's SYSTEM
    # OpenSSL (whose Libs.private then leaks zlib/brotli/zstd onto the link
    # line as NEEDED entries). Clear those cached results so the query
    # re-runs against our .pc files. Our own OPENSSL_* vars (no leading
    # underscore) are deliberately not matched.
    get_cmake_property(_openssl_cache_vars CACHE_VARIABLES)
    foreach(_v IN LISTS _openssl_cache_vars)
        if(_v MATCHES "^_OPENSSL_" OR _v MATCHES "^pkgcfg_lib__OPENSSL_"
           OR _v MATCHES "^__pkg_config_(checked|arguments).*OPENSSL")
            unset(${_v} CACHE)
        endif()
    endforeach()
endif()
find_package(OpenSSL REQUIRED)

# ── libcurl (auto-update HTTPS client, static) ──────────────────────────────
set(BUILD_CURL_EXE OFF CACHE BOOL "No curl tool" FORCE)
set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "Static libcurl" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Static libcurl" FORCE)
set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_TELNET ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_DICT ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_FILE ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_TFTP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_RTSP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_POP3 ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_IMAP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_SMTP ON CACHE BOOL "" FORCE)
set(CURL_DISABLE_GOPHER ON CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
set(ENABLE_ARES OFF CACHE BOOL "" FORCE)
set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
# One TLS stack on both presets: the static OpenSSL built above. No Schannel
# fork — Windows uses the same curl+OpenSSL as Linux, and the updater selects
# the Windows ROOT+CA store at runtime via CURLSSLOPT_NATIVE_CA.
set(CURL_USE_SCHANNEL OFF CACHE BOOL "" FORCE)
set(CURL_USE_OPENSSL ON CACHE BOOL "Static OpenSSL (built from source)" FORCE)
# Dependency lockdown: drop protocol/IDN/compression libs that would add
# NEEDED sonames (libssh2, libidn2, libz) to the release binary. The updater
# needs only HTTPS GET.
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB OFF CACHE BOOL "" FORCE)
# Do not let curl auto-detect C23 functions from the build machine's (newer)
# glibc — memset_explicit@GLIBC_2.43 broke the 26.12.0 release on Mint.
# Pre-seeding skips check_function_exists; curl then uses its portable
# memzero fallback, exactly as it does on old-glibc systems.
set(HAVE_MEMSET_EXPLICIT 0 CACHE BOOL "" FORCE)
FetchContent_Declare(
    curl
    GIT_REPOSITORY https://github.com/curl/curl.git
    GIT_TAG curl-8_23_0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(curl)
# curl's CMake may touch output dirs; keep artifacts in the project build dir.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Executables dir" FORCE)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Libraries dir" FORCE)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CACHE PATH "Archives dir" FORCE)

# Generate asset headers from binary assets (via xxd, requires vim-common)
set(ASSET_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${ASSET_GENERATED_DIR}")
execute_process(
    COMMAND xxd -i assets/interferogram_curve.png
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_FILE "${ASSET_GENERATED_DIR}/interferogram_curve.h"
    ERROR_VARIABLE XXD_ERR
)
if(NOT XXD_ERR STREQUAL "")
    message(FATAL_ERROR "Failed to generate asset header: ${XXD_ERR}")
endif()

execute_process(
    COMMAND xxd -i assets/icon.png
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    OUTPUT_FILE "${ASSET_GENERATED_DIR}/icon.h"
    ERROR_VARIABLE XXD_ERR
)
if(NOT XXD_ERR STREQUAL "")
    message(FATAL_ERROR "Failed to generate asset header: ${XXD_ERR}")
endif()

# Embed the user manual (docs/user_manual.html + docs/screenshots/**). The
# generator is dependency-driven, so editing the manual is picked up on the next
# build with no CMake changes — docs/user_manual.html stays the single source.
# CONFIGURE_DEPENDS re-runs configure when screenshots are added/removed.
file(GLOB_RECURSE USER_MANUAL_ASSETS CONFIGURE_DEPENDS LIST_DIRECTORIES false
     "${CMAKE_SOURCE_DIR}/docs/screenshots/*")
list(APPEND USER_MANUAL_ASSETS "${CMAKE_SOURCE_DIR}/docs/user_manual.html")
list(SORT USER_MANUAL_ASSETS)
set(USER_MANUAL_EMBED_CPP "${ASSET_GENERATED_DIR}/user_manual_embedded.cpp")

# A removed asset shrinks the glob, so the dependency-based rebuild sees nothing
# to trigger it and keeps the stale file embedded. Detect set changes against a
# stored hash and drop the output to force regeneration. Edits to existing files
# are still handled by DEPENDS (no recompile unless content changed).
string(SHA256 USER_MANUAL_ASSETS_HASH "${USER_MANUAL_ASSETS}")
set(USER_MANUAL_HASH_FILE "${ASSET_GENERATED_DIR}/user_manual_assets.hash")
set(USER_MANUAL_PREV_HASH "")
if(EXISTS "${USER_MANUAL_HASH_FILE}")
    file(READ "${USER_MANUAL_HASH_FILE}" USER_MANUAL_PREV_HASH)
    string(STRIP "${USER_MANUAL_PREV_HASH}" USER_MANUAL_PREV_HASH)
endif()
if(NOT USER_MANUAL_PREV_HASH STREQUAL USER_MANUAL_ASSETS_HASH)
    file(REMOVE "${USER_MANUAL_EMBED_CPP}")
    file(WRITE "${USER_MANUAL_HASH_FILE}" "${USER_MANUAL_ASSETS_HASH}\n")
endif()

add_custom_command(
    OUTPUT "${USER_MANUAL_EMBED_CPP}"
    COMMAND ${CMAKE_COMMAND}
            -DDOCS_DIR=${CMAKE_SOURCE_DIR}/docs
            -DOUT_CPP=${USER_MANUAL_EMBED_CPP}
            -P "${CMAKE_SOURCE_DIR}/cmake/gen_manual_assets.cmake"
    DEPENDS ${USER_MANUAL_ASSETS}
            "${CMAKE_SOURCE_DIR}/cmake/gen_manual_assets.cmake"
    COMMENT "Embedding user manual"
    VERBATIM
)

# Find required packages
find_package(OpenGL REQUIRED)
if(NOT WIN32)
    find_package(X11 REQUIRED)
endif()



# Fix case-sensitive header includes on MinGW cross-compilation
if(MINGW)
    include_directories(${CMAKE_SOURCE_DIR}/cmake/mingw-case-fix/include)
endif()

# ImGui is now handled by FetchContent
include_directories(
    ${OPENGL_INCLUDE_DIR}
    ${glfw_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/core
    ${CMAKE_SOURCE_DIR}/ui
    ${CMAKE_SOURCE_DIR}/panels
    ${CMAKE_SOURCE_DIR}/session
    ${CMAKE_SOURCE_DIR}/workspace
    ${CMAKE_SOURCE_DIR}/hitran
    ${CMAKE_SOURCE_DIR}/io
    ${CMAKE_SOURCE_DIR}/updater
    ${CMAKE_SOURCE_DIR}/headless
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${implot_SOURCE_DIR}
    ${implot3d_SOURCE_DIR}
    ${tinyfiledialogs_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/fftw-3.3.10/api  # FFTW headers
    ${CMAKE_BINARY_DIR}/generated        # xxd-generated asset headers
)

# Platform-specific sources
set(PLATFORM_SOURCES
    core/glibc_compat.cpp
)
if(WIN32)
    set(PLATFORM_SOURCES)  # glibc_compat.cpp is Linux/GLIBC-specific
endif()

# Add executable
add_executable(fts_data_explorer
    main.cpp
    core/app_state.cpp
    headless/headless.cpp
    panels/spectrum.cpp
    panels/spectral_plot.cpp
    panels/minmax_decimation.cpp
    panels/average_spectrum.cpp
    panels/hitran_panel.cpp
    panels/snr_spectrum.cpp
    panels/allan_variance.cpp
    panels/t100.cpp
    workspace/spectral_toolbox.cpp
    workspace/apodization.cpp
    panels/export.cpp
    ui/theme.cpp
    io/converter.cpp
    updater/updater_sha256.cpp
    updater/updater_paths.cpp
    updater/updater_logic.cpp
    updater/updater_config.cpp
    updater/updater_http.cpp
    updater/updater_service.cpp
    io/process_runner.cpp
    io/file_stream.cpp
    io/app_dirs.cpp
    io/user_manual.cpp
    io/open_default.cpp
    "${USER_MANUAL_EMBED_CPP}"
    panels/conversion_screen.cpp
    updater/updater_dialog.cpp
    ui/file_browser.cpp
    panels/welcome.cpp
    panels/about.cpp
    ui/window.cpp
    ui/app_loop.cpp
    ui/menu_bar.cpp
    ui/layout_persistence.cpp
    panels/files_panel.cpp
    panels/interferogram_view.cpp
    panels/metadata_panel.cpp
    session/workspace_session.cpp
    session/multi_workspace_store.cpp
    session/session_tab.cpp
    session/spectral_pool.cpp
    session/environment_session.cpp
    session/wrap_text.cpp
    session/batch_engine.cpp
    ${PLATFORM_SOURCES}
    ${EXTRA_SOURCES}
)

# fts_hdf integration (unconditional — .h5 is the only runtime input)
target_sources(fts_data_explorer PRIVATE workspace/workspace_reader.cpp)
target_sources(fts_data_explorer PRIVATE workspace/interferogram_trim.cpp)
target_link_libraries(fts_data_explorer fts_hdf)

# Platform-specific compile options
if(WIN32)
    target_compile_options(fts_data_explorer PRIVATE
        $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
    )
else()
    # Avoid __isoc23_* functions (GLIBC_2.38) and fortified functions
    # that use newer GLIBC symbol versions.
    target_compile_options(fts_data_explorer PRIVATE
        -U_GNU_SOURCE
        -D_DEFAULT_SOURCE
        -D_FORTIFY_SOURCE=0
        -U_FORTIFY_SOURCE
        -march=x86-64-v3
        $<$<COMPILE_LANGUAGE:C>:-std=gnu11>
    )
endif()

# Platform-specific linker options
if(NOT WIN32)
    target_link_options(fts_data_explorer PRIVATE
        ${GLIBCOMPAT_WRAP}
    )
else()
    target_link_options(fts_data_explorer PRIVATE
        -static
        # WINDOWS subsystem: MinGW defaults to CONSOLE, which makes Windows
        # allocate an empty terminal window for every Explorer launch. CLI
        # invocations (headless flags) reattach to the calling console in
        # main() — the plain main() entry keeps working (MinGW-w64 links a
        # default WinMain stub that calls it).
        -mwindows
    )
endif()

# Link libraries
target_link_libraries(fts_data_explorer
    ${OPENGL_LIBRARIES}
    glfw
    fftw3
    fftw3_threads
    nlohmann_json::nlohmann_json
    CURL::libcurl
)

# Platform-specific libraries
if(NOT WIN32)
    target_link_libraries(fts_data_explorer
        GL
        X11
        m
        pthread
        dl
    )
else()
    target_link_libraries(fts_data_explorer
        pthread
        shell32
        crypt32
        ws2_32
        advapi32
    )
endif()



# Add compile definitions for imgui
target_compile_definitions(fts_data_explorer PRIVATE
    IMGUI_IMPL_OPENGL_LOADER_GLAD=0
    IMGUI_USER_CONFIG="imconfig_custom.h"
)

# Strip .note.gnu.property to remove inherited x86-64-v4 ISA requirement from
# system libraries (glibc/libstdc++ compiled with AVX-512), allowing the binary
# to run on CPUs that only support up to x86-64-v3 (e.g. Zen 2).
if(NOT WIN32)
    add_custom_command(TARGET fts_data_explorer POST_BUILD
        COMMAND objcopy -R .note.gnu.property "$<TARGET_FILE:fts_data_explorer>"
        COMMENT "Stripping .note.gnu.property (x86 ISA requirements from system libs)"
    )
endif()

# Install targets (optional)
install(TARGETS fts_data_explorer DESTINATION bin)

# ── fts_session_roundtrip (M2.1/M2.7): park/resume equality harness ─────────
# Python cannot reach AppState, so the session-level round-trip test is C++.
# Links the app's non-GUI state + the panel render objects (they reference
# ImGui/ImPlot/GLFW symbols even though this binary never opens a window).
add_executable(fts_session_roundtrip
    session/session_roundtrip.cpp
    core/app_state.cpp
    io/file_stream.cpp
    session/workspace_session.cpp
    session/spectral_pool.cpp
    session/environment_session.cpp
    session/wrap_text.cpp
    session/multi_workspace_store.cpp
    session/batch_engine.cpp
    ui/layout_persistence.cpp
    panels/interferogram_view.cpp
    panels/spectrum.cpp
    panels/spectral_plot.cpp
    panels/minmax_decimation.cpp
    panels/average_spectrum.cpp
    panels/hitran_panel.cpp
    panels/snr_spectrum.cpp
    panels/allan_variance.cpp
    panels/t100.cpp
    panels/export.cpp
    workspace/spectral_toolbox.cpp
    workspace/apodization.cpp
    workspace/workspace_reader.cpp
    workspace/interferogram_trim.cpp
    ui/file_browser.cpp
    ui/theme.cpp
    ${PLATFORM_SOURCES}
    ${EXTRA_SOURCES}
)
target_link_libraries(fts_session_roundtrip
    fts_hdf
    fftw3
    fftw3_threads
    ${OPENGL_LIBRARIES}
    glfw
    nlohmann_json::nlohmann_json
)
if(NOT WIN32)
    target_link_libraries(fts_session_roundtrip GL X11 m pthread dl)
endif()
target_compile_definitions(fts_session_roundtrip PRIVATE
    IMGUI_IMPL_OPENGL_LOADER_GLAD=0
    IMGUI_USER_CONFIG="imconfig_custom.h"
)
target_include_directories(fts_session_roundtrip PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/core
    ${CMAKE_SOURCE_DIR}/ui
    ${CMAKE_SOURCE_DIR}/panels
    ${CMAKE_SOURCE_DIR}/session
    ${CMAKE_SOURCE_DIR}/workspace
    ${CMAKE_SOURCE_DIR}/hitran
    ${CMAKE_SOURCE_DIR}/io
    ${CMAKE_SOURCE_DIR}/headless
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${implot_SOURCE_DIR}
    ${implot3d_SOURCE_DIR}
    ${tinyfiledialogs_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/fftw-3.3.10/api
)
if(NOT WIN32)
    target_link_options(fts_session_roundtrip PRIVATE ${GLIBCOMPAT_WRAP})
    target_compile_options(fts_session_roundtrip PRIVATE
        -U_GNU_SOURCE -D_DEFAULT_SOURCE -D_FORTIFY_SOURCE=0 -U_FORTIFY_SOURCE
        -march=x86-64-v3
    )
endif()

# ── fts_multi_workspace_roundtrip (M2.4): multi-workspace CLI driver for the h5py suite ───
# Modes: create/add/remove/list/load/sniff/save-source (+ --slow-save kill test).
# Links only the hdf layer + multi_workspace_store (no ImGui/GLFW).
add_executable(fts_multi_workspace_roundtrip
    session/multi_workspace_roundtrip.cpp
    session/multi_workspace_store.cpp
    ${PLATFORM_SOURCES}
)
target_link_libraries(fts_multi_workspace_roundtrip
    fts_hdf
    nlohmann_json::nlohmann_json
)
target_compile_definitions(fts_multi_workspace_roundtrip PRIVATE
    IMGUI_USER_CONFIG="imconfig_custom.h"
)
target_include_directories(fts_multi_workspace_roundtrip PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/core
    ${CMAKE_SOURCE_DIR}/session
    ${CMAKE_SOURCE_DIR}/workspace
    ${CMAKE_SOURCE_DIR}/io
    ${CMAKE_SOURCE_DIR}/headless
    ${imgui_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/fftw-3.3.10/api
)
if(NOT WIN32)
    target_link_options(fts_multi_workspace_roundtrip PRIVATE ${GLIBCOMPAT_WRAP})
    target_compile_options(fts_multi_workspace_roundtrip PRIVATE
        -U_GNU_SOURCE -D_DEFAULT_SOURCE -D_FORTIFY_SOURCE=0 -U_FORTIFY_SOURCE
        -march=x86-64-v3
    )
endif()
