cmake_minimum_required(VERSION 3.26)

# Use the Saturn toolchain unless the caller picked one.
if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/sh2-yaul-toolchain.cmake")
endif()

project(kretsa VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()
# -Og keeps a debug build fast enough to stream audio; release goes -O2.
set(CMAKE_C_FLAGS_DEBUG "-Og -g -DDEBUG")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

include(cmake/SaturnDisc.cmake)

# Track library produced by tools/trackconv.py
set(KRETSA_LIBRARY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/library/TRACKS" CACHE PATH
    "Converted track library to put on the disc")
if(NOT EXISTS "${KRETSA_LIBRARY_DIR}/TRACKS.DB")
    message(WARNING "No track library at ${KRETSA_LIBRARY_DIR}. Run:\n"
                    "  python tools/trackconv.py source-tracks\n"
                    "The disc will boot without tracks.")
    set(library_dirs)
else()
    set(library_dirs "${KRETSA_LIBRARY_DIR}")
endif()

set(KRETSA_SELFTEST 0 CACHE STRING
    "Play a fixed script for tools/verify_playback.py: 0 off, 1 one deck, 2 two decks")

option(KRETSA_BENCH "Boot into the bus benchmark (src/bench.c) instead of the decks" OFF)

add_executable(kretsa
    src/main.c
    src/deck.c
    src/bench.c
)
target_include_directories(kretsa PRIVATE src)
# The ADPCM decoder runs in the VBlank interrupt for both decks: always optimise it.
set_source_files_properties(src/deck.c PROPERTIES COMPILE_OPTIONS "-O2")
if(KRETSA_BENCH)
    target_compile_definitions(kretsa PRIVATE KRETSA_BENCH)
endif()
if(KRETSA_SELFTEST)
    target_compile_definitions(kretsa PRIVATE KRETSA_SELFTEST=${KRETSA_SELFTEST})
endif()
target_compile_options(kretsa PRIVATE
    -Wall -Wextra -Wshadow -Wduplicated-cond -Wduplicated-branches
    -Wnull-dereference -Wno-format -Wno-main)

saturn_add_disc(kretsa
    PROGRAM kretsa
    TITLE "Kretsa"
    VERSION V0.100
    FILES disc/ABS.TXT disc/BIB.TXT disc/CPY.TXT
    DIRECTORIES ${library_dirs}
)
