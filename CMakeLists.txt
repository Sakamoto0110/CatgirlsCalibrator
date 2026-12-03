cmake_minimum_required(VERSION 3.25)
project(CatGirlGraphExplorer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT PIXIE_ENGINE_MODE STREQUAL "PACKAGE" OR NOT PIXIE_SDK_ROOT OR PIXIE_ENGINE_DIR)
    message(FATAL_ERROR "Select the admitted installed PixieEngine SDK in PACKAGE mode.")
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config/baseline.json" explorer_baseline)
string(JSON expected_hash GET "${explorer_baseline}" catalogSha256)
string(JSON expected_profile GET "${explorer_baseline}" profile)
string(JSON expected_version GET "${explorer_baseline}" productVersion)
file(SHA256 "${PIXIE_SDK_ROOT}/sdk.json" installed_hash)
if(NOT installed_hash STREQUAL expected_hash OR NOT PIXIE_SDK_PROFILE STREQUAL expected_profile)
    message(FATAL_ERROR "The selected Pixie catalog or profile differs from config/baseline.json.")
endif()
find_package(PixieEngine CONFIG REQUIRED
    PATHS "${PIXIE_SDK_ROOT}/lib/cmake/PixieEngine" NO_DEFAULT_PATH)

add_executable(baseline-sdk-consumer tests/SdkIdentity.cpp)
target_link_libraries(baseline-sdk-consumer PRIVATE Pixie::Runtime)
pixie_stage_runtime(baseline-sdk-consumer)

add_library(explorer-model STATIC src/Graph.cpp src/Layout.cpp src/Navigation.cpp src/Semantic.cpp src/Revision.cpp
    src/RelationView.cpp src/ManualLinks.cpp src/ManualEditor.cpp src/Constraints.cpp)
target_include_directories(explorer-model PUBLIC src PRIVATE third_party)
target_link_libraries(explorer-model PUBLIC Pixie::Render PRIVATE bcrypt)
target_compile_options(explorer-model PRIVATE /utf-8)

add_executable(CatGirlGraphExplorer
    src/Main.cpp src/Interaction.cpp src/PlatformInput.cpp src/Renderer.cpp src/SceneGeometry.cpp src/ScaleBenchmark.cpp)
target_link_libraries(CatGirlGraphExplorer PRIVATE explorer-model Pixie::Platform Pixie::Runtime bcrypt psapi)
target_include_directories(CatGirlGraphExplorer PRIVATE third_party)
target_compile_options(CatGirlGraphExplorer PRIVATE /utf-8)
target_compile_definitions(CatGirlGraphExplorer PRIVATE EXPLORER_PIXIE_VERSION="${expected_version}")
set_target_properties(CatGirlGraphExplorer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/explorer")
pixie_stage_runtime(CatGirlGraphExplorer)
set(explorer_dataset "${CMAKE_CURRENT_SOURCE_DIR}/data/graph.json")
set(explorer_macro_map "${CMAKE_CURRENT_SOURCE_DIR}/data/mapa_macros_grafo.json")
add_custom_target(explorer-data ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:CatGirlGraphExplorer>/data"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${explorer_dataset}" "$<TARGET_FILE_DIR:CatGirlGraphExplorer>/data/graph.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${explorer_macro_map}" "$<TARGET_FILE_DIR:CatGirlGraphExplorer>/data/mapa_macros_grafo.json"
    VERBATIM)
add_dependencies(CatGirlGraphExplorer explorer-data)

include(CTest)
if(BUILD_TESTING)
    add_executable(explorer-model-tests tests/GraphTests.cpp)
    target_link_libraries(explorer-model-tests PRIVATE explorer-model)
    target_compile_options(explorer-model-tests PRIVATE /utf-8)
    pixie_stage_runtime(explorer-model-tests)
    file(SHA256 "${explorer_dataset}" explorer_dataset_hash)
    add_test(NAME graph-model-layout COMMAND explorer-model-tests "${explorer_dataset}" "${explorer_macro_map}" "${explorer_dataset_hash}")
    add_executable(authored-overlay-tests tests/ManualLinksTests.cpp)
    target_link_libraries(authored-overlay-tests PRIVATE explorer-model)
    target_include_directories(authored-overlay-tests PRIVATE third_party)
    target_compile_options(authored-overlay-tests PRIVATE /utf-8)
    pixie_stage_runtime(authored-overlay-tests)
    add_test(NAME authored-overlay-persistence COMMAND authored-overlay-tests "${explorer_dataset}" "${explorer_macro_map}" "${explorer_dataset_hash}")
    add_executable(constraint-tests tests/ConstraintTests.cpp)
    target_link_libraries(constraint-tests PRIVATE explorer-model)
    target_compile_options(constraint-tests PRIVATE /utf-8)
    pixie_stage_runtime(constraint-tests)
    add_test(NAME partial-catalog-constraints COMMAND constraint-tests "${explorer_dataset}")
endif()
