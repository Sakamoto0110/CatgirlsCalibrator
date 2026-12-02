cmake_minimum_required(VERSION 3.25)
project(CatGirlGraphExplorer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT PIXIE_ENGINE_MODE STREQUAL "PACKAGE" OR NOT PIXIE_SDK_ROOT OR PIXIE_ENGINE_DIR)
    message(FATAL_ERROR "Select the admitted installed PixieEngine SDK in PACKAGE mode.")
endif()
find_package(PixieEngine CONFIG REQUIRED
    PATHS "${PIXIE_SDK_ROOT}/lib/cmake/PixieEngine" NO_DEFAULT_PATH)

add_executable(baseline-sdk-consumer tests/SdkIdentity.cpp)
target_link_libraries(baseline-sdk-consumer PRIVATE Pixie::Runtime)
pixie_stage_runtime(baseline-sdk-consumer)
