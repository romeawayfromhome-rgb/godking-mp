# GodkingMP — client plugin build (MSVC x64, ViceHook v0.3.2 SDK).
# Run build-mp.bat on Randy Marsh. Output: GodkingMP.asi (+ .lib/.exp).
# SDK layout is the same ViceHook v0.3.2 release zip as the trainer build:
#   ../build/vicehook/SDK/inc + ../build/vicehook/SDK/lib/ViceHook.lib
# This CMakeLists lives in godking-mods/multiplayer/ so the MP build stays
# separate from the trainer build in godking-mods/build/.
cmake_minimum_required(VERSION 3.21)
project(GodkingMP CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SDK_INC "${CMAKE_CURRENT_SOURCE_DIR}/../build/vicehook/SDK/inc")
set(VICEHOOK_LIB "${CMAKE_CURRENT_SOURCE_DIR}/../build/vicehook/SDK/lib/ViceHook.lib")

add_library(GodkingMP SHARED GodkingMP.cpp)
target_include_directories(GodkingMP PRIVATE ${SDK_INC} ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GodkingMP PRIVATE ${VICEHOOK_LIB})
set_target_properties(GodkingMP PROPERTIES
  OUTPUT_NAME "GodkingMP"
  SUFFIX ".asi")
