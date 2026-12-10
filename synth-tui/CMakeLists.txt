cmake_minimum_required(VERSION 3.16)
project(synth-tui CXX)

# The engine is ISO C++20; compiler extensions are switched off.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")

# The engine: by default the submodule of this repository; another checkout
# can be given with -DSYNTH_DIR=<path>.
set(SYNTH_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../synth CACHE PATH "Directory of the synth engine")

add_executable(synth-tui
    main.cpp
    ${SYNTH_DIR}/oscillator.cpp
    ${SYNTH_DIR}/adsr.cpp
    ${SYNTH_DIR}/voice.cpp
)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(PORTMIDI REQUIRED portmidi)
pkg_check_modules(PORTAUDIO REQUIRED portaudio-2.0)

target_include_directories(synth-tui PRIVATE ${PORTMIDI_INCLUDE_DIRS} ${PORTAUDIO_INCLUDE_DIRS} ${SYNTH_DIR})
target_link_libraries(synth-tui PRIVATE ${PORTMIDI_LIBRARIES} ${PORTAUDIO_LIBRARIES} Threads::Threads)
target_compile_options(synth-tui PRIVATE -Wall -Wextra)

# Sixteen slots, and a gain per voice that leaves room for chords.
target_compile_definitions(synth-tui PRIVATE SYNTH_N_VOICES=16 SYNTH_HEADROOM=0.15)
