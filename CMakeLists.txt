cmake_minimum_required(VERSION 3.20)
project(PumpkinSkills LANGUAGES CXX)

# Path to a PumpkinLoader checkout (https://github.com/surgamingoninsulin/PumpkinLoader).
# Only its headers are used: include/PumpkinLoader/*.h(pp) and third_party/{nlohmann,stb}.
set(PUMPKINLOADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/PumpkinLoader" CACHE PATH "PumpkinLoader source checkout")
if(NOT EXISTS "${PUMPKINLOADER_DIR}/include/PumpkinLoader/PumpkinLoader.h")
    message(FATAL_ERROR "PumpkinLoader not found at ${PUMPKINLOADER_DIR}. "
        "Clone it there or pass -DPUMPKINLOADER_DIR=<path>.")
endif()

# Same settings as PumpkinLoader's own build.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
string(REPLACE "/EHsc" "/EHa" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
add_compile_options(/Brepro)
add_link_options(/Brepro)

add_library(PumpkinSkills SHARED PumpkinSkills.cpp)
target_compile_options(PumpkinSkills PRIVATE /W4 /permissive- /utf-8)
target_include_directories(PumpkinSkills PRIVATE
    "${PUMPKINLOADER_DIR}/include"
    "${PUMPKINLOADER_DIR}/third_party")
set_target_properties(PumpkinSkills PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinSkills"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/PumpkinSkills")
foreach(f mod.json skills.ini skills.json art/xp_bar_empty.png art/xp_bar_full.png)
    configure_file(${f} "${CMAKE_BINARY_DIR}/mods/PumpkinSkills/${f}" COPYONLY)
endforeach()
