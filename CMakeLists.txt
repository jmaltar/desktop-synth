cmake_minimum_required(VERSION 3.10)
project(desktop-synth)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
option(SYNTH_USE_DOUBLE "Build synth using double precision sample_t" OFF)

set(SYNTH_DIR ${CMAKE_CURRENT_SOURCE_DIR}/synth)

add_executable(desktop-synth
        main.cpp
        midi.cpp
        audio.cpp
        clock.cpp
        ${SYNTH_DIR}/oscillator.cpp
        ${SYNTH_DIR}/adsr.cpp
        ${SYNTH_DIR}/voice.cpp
        ${SYNTH_DIR}/synth.cpp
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