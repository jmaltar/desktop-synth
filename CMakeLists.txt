cmake_minimum_required(VERSION 3.10)
project(desktop-synth)

# The engine is ISO C++20; compiler extensions are switched off.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Without a build type CMake passes no optimization flag at all.
if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")

option(SYNTH_USE_DOUBLE "Build synth using double precision sample_t" OFF)

# The engine. By default the submodule; another checkout of it can be given
# with -DSYNTH_DIR=<path>.
set(SYNTH_DIR ${CMAKE_CURRENT_SOURCE_DIR}/synth CACHE PATH "Directory of the synth engine")

add_executable(desktop-synth
        main.cpp
        midi.cpp
        audio.cpp
        ${SYNTH_DIR}/oscillator.cpp
        ${SYNTH_DIR}/adsr.cpp
        ${SYNTH_DIR}/voice.cpp
)

find_package(PkgConfig REQUIRED)
pkg_check_modules(PORTMIDI REQUIRED portmidi)
pkg_check_modules(PORTAUDIO REQUIRED portaudio-2.0)

target_include_directories(desktop-synth PRIVATE ${PORTMIDI_INCLUDE_DIRS} ${PORTAUDIO_INCLUDE_DIRS} ${SYNTH_DIR})
target_link_libraries(desktop-synth PRIVATE ${PORTMIDI_LIBRARIES} ${PORTAUDIO_LIBRARIES})

target_compile_definitions(desktop-synth PRIVATE SYNTH_N_VOICES=4 SYNTH_HEADROOM=0.2)

if(SYNTH_USE_DOUBLE)
        target_compile_definitions(desktop-synth PRIVATE SYNTH_SAMPLE_USE_DOUBLE=1)
endif()