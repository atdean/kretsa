# CMake toolchain for the Saturn master/slave SH-2, using libyaul.
#
# Expects the toolchain and libyaul installed by tools/toolchain/setup-wsl.sh
# (default /opt/tool-chains/sh2eb-elf). Override with -DYAUL_INSTALL_ROOT=...
# or the YAUL_INSTALL_ROOT environment variable.

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR sh2)

if(NOT YAUL_INSTALL_ROOT)
    if(DEFINED ENV{YAUL_INSTALL_ROOT})
        set(YAUL_INSTALL_ROOT "$ENV{YAUL_INSTALL_ROOT}")
    else()
        set(YAUL_INSTALL_ROOT /opt/tool-chains/sh2eb-elf)
    endif()
endif()
set(YAUL_INSTALL_ROOT "${YAUL_INSTALL_ROOT}" CACHE PATH "libyaul/toolchain install root")
set(YAUL_ARCH_SH_PREFIX sh2eb-elf CACHE STRING "SH-2 toolchain prefix")
# try_compile and sub-builds re-read this file; pass the settings through.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES YAUL_INSTALL_ROOT YAUL_ARCH_SH_PREFIX)

set(_bin "${YAUL_INSTALL_ROOT}/bin/${YAUL_ARCH_SH_PREFIX}")
set(CMAKE_C_COMPILER   "${_bin}-gcc")
set(CMAKE_CXX_COMPILER "${_bin}-g++")
set(CMAKE_ASM_COMPILER "${_bin}-gcc")
set(CMAKE_AR           "${_bin}-gcc-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB       "${_bin}-gcc-ranlib" CACHE FILEPATH "")
set(CMAKE_NM           "${_bin}-gcc-nm" CACHE FILEPATH "")
set(CMAKE_OBJCOPY      "${_bin}-objcopy" CACHE FILEPATH "")
set(CMAKE_OBJDUMP      "${_bin}-objdump" CACHE FILEPATH "")

# No hosted libc to link test programs against.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# yaul.specs: -m2 -mb, freestanding, LTO, function/data sections, libyaul's
# crt0 + linker script. Same flags libyaul's own build.pre.mk uses.
set(_specs "-specs=yaul.specs -specs=yaul-main.specs")
set(CMAKE_C_FLAGS_INIT   "${_specs} -I${YAUL_INSTALL_ROOT}/${YAUL_ARCH_SH_PREFIX}/include/yaul")
set(CMAKE_CXX_FLAGS_INIT "${_specs} -specs=yaul-main-c++.specs -I${YAUL_INSTALL_ROOT}/${YAUL_ARCH_SH_PREFIX}/include/yaul")
set(CMAKE_ASM_FLAGS_INIT "-m2 -mb")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -Wl,--gc-sections")

set(CMAKE_FIND_ROOT_PATH "${YAUL_INSTALL_ROOT}/${YAUL_ARCH_SH_PREFIX}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
