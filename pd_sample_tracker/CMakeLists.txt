cmake_minimum_required(VERSION 3.14)
set(CMAKE_C_STANDARD 11)

set(ENVSDK $ENV{PLAYDATE_SDK_PATH})
if (NOT ${ENVSDK} STREQUAL "")
    file(TO_CMAKE_PATH ${ENVSDK} SDK)
else()
    execute_process(
        COMMAND bash -c "egrep '^\\s*SDKRoot' $HOME/.Playdate/config"
        COMMAND head -n 1
        COMMAND cut -c9-
        OUTPUT_VARIABLE SDK
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
endif()
if (NOT EXISTS ${SDK})
    message(FATAL_ERROR "SDK Path not found; set ENV value PLAYDATE_SDK_PATH")
    return()
endif()

set(CMAKE_CONFIGURATION_TYPES "Debug;Release")
set(CMAKE_XCODE_GENERATE_SCHEME TRUE)

set(PLAYDATE_GAME_NAME pd_sample_tracker)
set(PLAYDATE_GAME_DEVICE pd_sample_tracker_DEVICE)

project(${PLAYDATE_GAME_NAME} C ASM)

set(SOURCES
    Source/pdex.c
    Source/sysfix.c
)

if (TOOLCHAIN STREQUAL "armgcc")
    add_executable(${PLAYDATE_GAME_DEVICE} ${SOURCES})
    target_compile_options(${PLAYDATE_GAME_DEVICE} PRIVATE -Wall -Wno-unused-parameter)
else()
    add_library(${PLAYDATE_GAME_NAME} SHARED ${SOURCES})
    target_compile_options(${PLAYDATE_GAME_NAME} PRIVATE -Wall -Wno-unused-parameter)
endif()

include(${SDK}/C_API/buildsupport/playdate_game.cmake)
