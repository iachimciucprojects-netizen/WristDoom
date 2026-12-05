cmake_minimum_required(VERSION 3.22.1)
project(wristdoom C)

file(GLOB DOOM_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/doomgeneric/*.c)

add_library(wristdoom SHARED wristdoom.c sound.c ${DOOM_SOURCES})

target_include_directories(wristdoom PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/doomgeneric)
target_compile_definitions(wristdoom PRIVATE
    DOOMGENERIC_RESX=320
    DOOMGENERIC_RESY=200
    FEATURE_SOUND
    _DEFAULT_SOURCE)
target_compile_options(wristdoom PRIVATE
    -O2
    -fno-strict-aliasing
    -fcommon
    -Wno-implicit-function-declaration
    -Wno-int-conversion
    -Wno-incompatible-pointer-types
    -Wno-incompatible-function-pointer-types
    -Wno-pointer-sign
    -Wno-format
    -Wno-unused-value
    -Wno-parentheses
    -Wno-dangling-else
    -Wno-deprecated-non-prototype)
target_link_libraries(wristdoom android log aaudio)
