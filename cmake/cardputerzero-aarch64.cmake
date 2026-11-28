#
# SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
#
# SPDX-License-Identifier: MIT
#
# CardputerZero aarch64 cross toolchain.
# The BSP under .cache/sdk_bsp-src is a sysroot: it contains target headers,
# target libraries, startup objects, and pkg-config metadata, but no CMake project.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(TZ_MULTIARCH aarch64-linux-gnu CACHE STRING "Target Debian multiarch tuple")

get_filename_component(_TZ_PROJECT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_TZ_CACHE_DIR "${_TZ_PROJECT_ROOT}/.cache")
set(_TZ_DEFAULT_SYSROOT "${_TZ_CACHE_DIR}/sdk_bsp-src")

set(TZ_SDK_ROOT "${_TZ_DEFAULT_SYSROOT}" CACHE PATH "Path to CardputerZero BSP sysroot")
# CMake re-runs this toolchain inside try_compile scratch projects without the
# original -D cache entries; forward the sysroot location so the check below
# sees the same path there.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES TZ_SDK_ROOT)
set(TZ_SDK_VERSION "v0.0.4" CACHE STRING "CardputerZero BSP release version")
set(TZ_SDK_URL "https://github.com/CardputerZero/M5CardputerZero-UserDemo/releases/download/${TZ_SDK_VERSION}/sdk_bsp.tar.gz" CACHE STRING "CardputerZero BSP archive URL")
set(TZ_ALLOW_FETCH_DEPS OFF CACHE BOOL "Allow downloading the CardputerZero BSP when the sysroot is missing")

find_program(_TZ_C_COMPILER NAMES aarch64-linux-gnu-gcc REQUIRED)
find_program(_TZ_CXX_COMPILER NAMES aarch64-linux-gnu-g++ REQUIRED)

# CMAKE_SYSROOT must exist before project() runs, otherwise CMake's compiler ABI
# checks fail before the main CMakeLists.txt has a chance to download anything.
if(NOT EXISTS "${TZ_SDK_ROOT}")
    if(NOT TZ_ALLOW_FETCH_DEPS)
        message(FATAL_ERROR
            "CardputerZero SDK sysroot not found: ${TZ_SDK_ROOT}\n"
            "Enable -DTZ_ALLOW_FETCH_DEPS=ON or provide -DTZ_SDK_ROOT=<path>."
        )
    endif()

    file(MAKE_DIRECTORY "${_TZ_CACHE_DIR}")
    get_filename_component(_TZ_SYSROOT_PARENT "${TZ_SDK_ROOT}" DIRECTORY)
    file(MAKE_DIRECTORY "${_TZ_SYSROOT_PARENT}")
    set(_TZ_SDK_ARCHIVE "${_TZ_CACHE_DIR}/sdk_bsp.tar.gz")

    message(STATUS "CardputerZero SDK sysroot missing, downloading BSP: ${TZ_SDK_URL}")
    file(DOWNLOAD
        "${TZ_SDK_URL}"
        "${_TZ_SDK_ARCHIVE}"
        SHOW_PROGRESS
        STATUS _TZ_DOWNLOAD_STATUS
        TIMEOUT 300
    )
    list(GET _TZ_DOWNLOAD_STATUS 0 _TZ_DOWNLOAD_CODE)
    list(GET _TZ_DOWNLOAD_STATUS 1 _TZ_DOWNLOAD_MESSAGE)
    if(NOT _TZ_DOWNLOAD_CODE EQUAL 0)
        message(FATAL_ERROR "Failed to download CardputerZero BSP: ${_TZ_DOWNLOAD_MESSAGE}")
    endif()

    message(STATUS "Extracting CardputerZero BSP to ${TZ_SDK_ROOT}")
    file(MAKE_DIRECTORY "${TZ_SDK_ROOT}")
    file(ARCHIVE_EXTRACT INPUT "${_TZ_SDK_ARCHIVE}" DESTINATION "${TZ_SDK_ROOT}")
endif()

if(NOT EXISTS "${TZ_SDK_ROOT}/usr/include" OR NOT EXISTS "${TZ_SDK_ROOT}/usr/lib")
    file(GLOB _TZ_EXTRACTED_DIRS LIST_DIRECTORIES true "${TZ_SDK_ROOT}/*")
    foreach(_TZ_EXTRACTED_DIR IN LISTS _TZ_EXTRACTED_DIRS)
        if(EXISTS "${_TZ_EXTRACTED_DIR}/usr/include" AND EXISTS "${_TZ_EXTRACTED_DIR}/usr/lib")
            set(TZ_SDK_ROOT "${_TZ_EXTRACTED_DIR}" CACHE PATH "Path to CardputerZero BSP sysroot" FORCE)
            message(STATUS "Using extracted CardputerZero sysroot: ${TZ_SDK_ROOT}")
            break()
        endif()
    endforeach()
endif()

if(NOT EXISTS "${TZ_SDK_ROOT}/usr/include" OR NOT EXISTS "${TZ_SDK_ROOT}/usr/lib")
    message(FATAL_ERROR
        "CardputerZero SDK sysroot appears incomplete: ${TZ_SDK_ROOT}\n"
        "Expected usr/include and usr/lib after extracting sdk_bsp.tar.gz."
    )
endif()

set(CMAKE_SYSROOT "${TZ_SDK_ROOT}" CACHE PATH "Sysroot used for CardputerZero cross builds" FORCE)
set(CMAKE_SYSROOT_COMPILE "${CMAKE_SYSROOT}" CACHE PATH "Compile sysroot used for CardputerZero cross builds" FORCE)
set(CMAKE_SYSROOT_LINK "${CMAKE_SYSROOT}" CACHE PATH "Link sysroot used for CardputerZero cross builds" FORCE)

set(CMAKE_C_COMPILER "${_TZ_C_COMPILER}" CACHE FILEPATH "aarch64 Linux C compiler" FORCE)
set(CMAKE_CXX_COMPILER "${_TZ_CXX_COMPILER}" CACHE FILEPATH "aarch64 Linux C++ compiler" FORCE)
set(CMAKE_LIBRARY_ARCHITECTURE "${TZ_MULTIARCH}")

set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}" CACHE STRING "Root paths for cross find_* calls" FORCE)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

list(PREPEND CMAKE_PREFIX_PATH
    "${CMAKE_SYSROOT}/usr"
    "${CMAKE_SYSROOT}/usr/lib/${TZ_MULTIARCH}/cmake"
    "${CMAKE_SYSROOT}/usr/local"
)

# Make pkg-config resolve BSP metadata as target paths instead of host paths.
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CMAKE_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR}
    "${CMAKE_SYSROOT}/usr/lib/${TZ_MULTIARCH}/pkgconfig:${CMAKE_SYSROOT}/usr/lib/pkgconfig:${CMAKE_SYSROOT}/usr/share/pkgconfig"
)

# The BSP includes GCC runtime/startup files. Use them during link tests and
# final links so crt*.o/libstdc++/libgcc are resolved from the sysroot first.
file(GLOB _TZ_GCC_RUNTIME_DIRS LIST_DIRECTORIES true "${CMAKE_SYSROOT}/usr/lib/gcc/${TZ_MULTIARCH}/*")
set(_TZ_MULTIARCH_LIB_DIR "${CMAKE_SYSROOT}/usr/lib/${TZ_MULTIARCH}")
if(_TZ_GCC_RUNTIME_DIRS)
    list(SORT _TZ_GCC_RUNTIME_DIRS COMPARE NATURAL ORDER DESCENDING)
    list(GET _TZ_GCC_RUNTIME_DIRS 0 TZ_GCC_RUNTIME_DIR)
    set(TZ_GCC_RUNTIME_DIR "${TZ_GCC_RUNTIME_DIR}" CACHE PATH "GCC runtime directory inside CardputerZero sysroot")
    set(_TZ_SYSROOT_LINK_FLAGS
        "-B${_TZ_MULTIARCH_LIB_DIR}/ -B${TZ_GCC_RUNTIME_DIR}/ -Wl,-rpath-link,${_TZ_MULTIARCH_LIB_DIR} -L${_TZ_MULTIARCH_LIB_DIR}"
    )
    set(CMAKE_EXE_LINKER_FLAGS_INIT "${CMAKE_EXE_LINKER_FLAGS_INIT} ${_TZ_SYSROOT_LINK_FLAGS}")
    set(CMAKE_SHARED_LINKER_FLAGS_INIT "${CMAKE_SHARED_LINKER_FLAGS_INIT} ${_TZ_SYSROOT_LINK_FLAGS}")
endif()
