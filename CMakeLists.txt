cmake_minimum_required(VERSION 3.25)
project(CatgirlsCalibrator LANGUAGES CXX)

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

# the nearest folder above this checkout that holds the shared SDKs, at any checkout depth
set(catgirls_workspace "")
get_filename_component(workspace_candidate "${CMAKE_CURRENT_SOURCE_DIR}" DIRECTORY)
while(workspace_candidate AND NOT catgirls_workspace)
    if(IS_DIRECTORY "${workspace_candidate}/SDKs/CatgirlEngine")
        set(catgirls_workspace "${workspace_candidate}")
    else()
        get_filename_component(workspace_parent "${workspace_candidate}" DIRECTORY)
        if(workspace_parent STREQUAL workspace_candidate)
            break()
        endif()
        set(workspace_candidate "${workspace_parent}")
    endif()
endwhile()
set(CATGIRL_CALIBRATOR_ENGINE_SDK_VERSION "0.2.0.0" CACHE STRING "Exact CatgirlEngine SDK version")
set(CATGIRL_ENGINE_SDK_ROOT "" CACHE PATH "Override the workspace CatgirlEngine SDK directory")
if(NOT CATGIRL_ENGINE_SDK_ROOT)
    if(NOT catgirls_workspace)
        message(FATAL_ERROR "SDKs/CatgirlEngine was not found above ${CMAKE_CURRENT_SOURCE_DIR}. Set CATGIRL_ENGINE_SDK_ROOT.")
    endif()
    set(CATGIRL_ENGINE_SDK_ROOT "${catgirls_workspace}/SDKs/CatgirlEngine/${CATGIRL_CALIBRATOR_ENGINE_SDK_VERSION}")
endif()
set(engine_manifest "${CATGIRL_ENGINE_SDK_ROOT}/manifest.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${engine_manifest}")
file(READ "${engine_manifest}" engine_sdk)
string(JSON engine_contract GET "${engine_sdk}" schemaVersion)
string(JSON engine_product GET "${engine_sdk}" product)
string(JSON engine_sdk_version GET "${engine_sdk}" version)
string(JSON engine_abi GET "${engine_sdk}" abiVersion)
string(JSON engine_platform GET "${engine_sdk}" platform)
string(JSON engine_configuration GET "${engine_sdk}" configuration)
string(JSON engine_sdk_id GET "${engine_sdk}" sdkId)
if(NOT engine_contract STREQUAL "catgirl.graph-engine-sdk/1" OR
   NOT engine_product STREQUAL "CatgirlEngine" OR
   NOT engine_sdk_version STREQUAL CATGIRL_CALIBRATOR_ENGINE_SDK_VERSION OR
   NOT engine_abi EQUAL 1 OR NOT engine_platform STREQUAL "win-x64" OR NOT engine_configuration STREQUAL "Release")
    message(FATAL_ERROR "Select the CatgirlEngine ${CATGIRL_CALIBRATOR_ENGINE_SDK_VERSION} Windows x64 Release SDK.")
endif()
string(JSON engine_runtime GET "${engine_sdk}" runtime)
string(JSON engine_import_library GET "${engine_sdk}" importLibrary)
string(JSON engine_cmake_dir GET "${engine_sdk}" cmakeDirectory)
string(JSON engine_runtime_sha256 GET "${engine_sdk}" files "${engine_runtime}")
foreach(engine_file IN ITEMS "${engine_runtime}" "${engine_import_library}"
        "include/CatgirlEngine/CatgirlEngine.h"
        "${engine_cmake_dir}/CatgirlEngineConfig.cmake"
        "${engine_cmake_dir}/CatgirlEngineConfigVersion.cmake"
        "${engine_cmake_dir}/CatgirlEngineTargets.cmake"
        "${engine_cmake_dir}/CatgirlEngineTargets-release.cmake")
    string(JSON expected_engine_hash GET "${engine_sdk}" files "${engine_file}")
    file(SHA256 "${CATGIRL_ENGINE_SDK_ROOT}/${engine_file}" installed_engine_hash)
    if(NOT installed_engine_hash STREQUAL expected_engine_hash)
        message(FATAL_ERROR "CatgirlEngine SDK hash mismatch: ${engine_file}")
    endif()
endforeach()
set(CatgirlEngine_DIR "${CATGIRL_ENGINE_SDK_ROOT}/${engine_cmake_dir}")
find_package(CatgirlEngine ${engine_sdk_version} EXACT CONFIG REQUIRED
    PATHS "${CatgirlEngine_DIR}" NO_DEFAULT_PATH)

function(stage_catgirl_engine target destination)
    add_custom_target(${target}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:CatgirlEngine::CatgirlEngine>" "${destination}"
        VERBATIM)
endfunction()

stage_catgirl_engine(explorer-engine-runtime "${CMAKE_BINARY_DIR}/explorer")
stage_catgirl_engine(explorer-tools-engine-runtime "${CMAKE_BINARY_DIR}/$<CONFIG>")

add_executable(baseline-sdk-consumer tests/SdkIdentity.cpp)
target_link_libraries(baseline-sdk-consumer PRIVATE Pixie::Runtime)
pixie_stage_runtime(baseline-sdk-consumer)

add_library(explorer-model STATIC src/Graph/Graph.cpp src/Layout/Layout.cpp src/Layout/ConnectedLayout.cpp src/Layout/ClusterLayout.cpp src/App/Navigation.cpp src/Graph/Semantic.cpp src/Graph/Revision.cpp
    src/Graph/RelationView.cpp src/Calibration/ManualLinks.cpp src/Calibration/ManualEditor.cpp src/Graph/Engine.cpp src/Graph/Constraints.cpp
    src/Graph/ConfigurationSearch.cpp src/Layout/AnchorRouting.cpp src/Calibration/WeightedPilot.cpp
    src/Calibration/Connections.cpp src/Calibration/DrawSimulation.cpp)
target_include_directories(explorer-model PUBLIC
    src src/App src/Graph src/Layout src/Calibration src/Rendering src/Diagnostics
    third_party)
target_link_libraries(explorer-model PUBLIC Pixie::Render CatgirlEngine::CatgirlEngine PRIVATE bcrypt)
target_compile_options(explorer-model PRIVATE /utf-8)
if(engine_sdk_version VERSION_GREATER_EQUAL "0.1.0.4")
    target_compile_definitions(explorer-model PUBLIC EXPLORER_CONNECTION_WEIGHT_EDIT=1)
endif()

add_executable(CatgirlsCalibrator
    src/App/Main.cpp src/App/Interaction.cpp src/App/PlatformInput.cpp src/Rendering/Renderer.cpp src/Rendering/SceneGeometry.cpp src/Diagnostics/ScaleBenchmark.cpp
    src/Rendering/VertexMarkers.cpp src/Rendering/EdgePass.cpp src/Rendering/SemanticRegions.cpp)
target_link_libraries(CatgirlsCalibrator PRIVATE explorer-model Pixie::Platform Pixie::Runtime bcrypt psapi)
target_include_directories(CatgirlsCalibrator PRIVATE third_party)
target_compile_options(CatgirlsCalibrator PRIVATE /utf-8)
target_compile_definitions(CatgirlsCalibrator PRIVATE EXPLORER_PIXIE_VERSION="${expected_version}"
    EXPLORER_ENGINE_VERSION="${engine_sdk_version}" EXPLORER_ENGINE_SDK_ID="${engine_sdk_id}"
    EXPLORER_ENGINE_SHA256="${engine_runtime_sha256}")
set_target_properties(CatgirlsCalibrator PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/explorer")
pixie_stage_runtime(CatgirlsCalibrator)
add_dependencies(CatgirlsCalibrator explorer-engine-runtime)
set(explorer_dataset "${CMAKE_CURRENT_SOURCE_DIR}/data/graph.json")
set(explorer_macro_map "${CMAKE_CURRENT_SOURCE_DIR}/data/mapa_macros_grafo.json")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(explorer_scene_dir "${CMAKE_BINARY_DIR}/scene25")
add_custom_command(OUTPUT "${explorer_scene_dir}/manifest.json"
    BYPRODUCTS "${explorer_scene_dir}/graph.json" "${explorer_scene_dir}/scene25.json"
        "${explorer_scene_dir}/mapa_macros_grafo.json"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_scene25.py"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${explorer_scene_dir}"
    DEPENDS tools/build_scene25.py tools/normalize.py tools/topology.py data/scene25.json
        data/source/catalog.json data/source/outfits.json data/source/prefabs.json
        data/graph.json data/layout-continuity.json data/mapa_macros_grafo.json VERBATIM)
add_custom_target(explorer-scene-data ALL DEPENDS "${explorer_scene_dir}/manifest.json")
set(CATGIRL_SCENE_CLI "${catgirls_workspace}/CatgirlsCLI/build/weighted/bin/catgirl-scene25.exe"
    CACHE FILEPATH "Built CatgirlsCLI catgirl-scene25 executable")
if(NOT catgirls_workspace AND NOT EXISTS "${CATGIRL_SCENE_CLI}")
    message(FATAL_ERROR "Set CATGIRL_SCENE_CLI to the executable from the qualified CLI package.")
endif()
add_custom_target(catgirl-scene25 ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CATGIRL_SCENE_CLI}"
        "${CMAKE_BINARY_DIR}/$<CONFIG>/catgirl-scene25.exe"
    DEPENDS "${CATGIRL_SCENE_CLI}"
    VERBATIM)
add_dependencies(catgirl-scene25 explorer-scene-data explorer-tools-engine-runtime)
add_custom_target(explorer-data ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:CatgirlsCalibrator>/data"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${explorer_dataset}" "$<TARGET_FILE_DIR:CatgirlsCalibrator>/data/graph.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${explorer_macro_map}" "$<TARGET_FILE_DIR:CatgirlsCalibrator>/data/mapa_macros_grafo.json"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:CatgirlsCalibrator>/data/scene25"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${explorer_scene_dir}/graph.json" "${explorer_scene_dir}/mapa_macros_grafo.json"
        "${explorer_scene_dir}/manifest.json" "${explorer_scene_dir}/scene25.json"
        "$<TARGET_FILE_DIR:CatgirlsCalibrator>/data/scene25"
    VERBATIM)
add_dependencies(explorer-data explorer-scene-data)
add_dependencies(CatgirlsCalibrator explorer-data)

include(CTest)
if(BUILD_TESTING)
    # Run this probe explicitly on a machine with a native OpenGL window.
    add_executable(edge-pass-tests EXCLUDE_FROM_ALL tests/EdgePassTests.cpp src/Rendering/EdgePass.cpp src/Rendering/VertexMarkers.cpp)
    target_link_libraries(edge-pass-tests PRIVATE explorer-model Pixie::Platform Pixie::Runtime)
    pixie_stage_runtime(edge-pass-tests)
    add_executable(explorer-model-tests tests/GraphTests.cpp)
    target_link_libraries(explorer-model-tests PRIVATE explorer-model)
    target_compile_options(explorer-model-tests PRIVATE /utf-8)
    pixie_stage_runtime(explorer-model-tests)
    add_dependencies(explorer-model-tests explorer-tools-engine-runtime)
    file(SHA256 "${explorer_dataset}" explorer_dataset_hash)
    add_test(NAME graph-model-layout COMMAND explorer-model-tests "${explorer_dataset}" "${explorer_macro_map}" "${explorer_dataset_hash}")
    add_executable(presentation-layout-tests tests/PresentationLayoutTests.cpp)
    target_link_libraries(presentation-layout-tests PRIVATE explorer-model)
    target_compile_options(presentation-layout-tests PRIVATE /utf-8)
    pixie_stage_runtime(presentation-layout-tests)
    add_dependencies(presentation-layout-tests explorer-scene-data explorer-tools-engine-runtime)
    add_test(NAME presentation-layout-default COMMAND presentation-layout-tests "${explorer_dataset}")
    add_test(NAME presentation-layout-scene25 COMMAND presentation-layout-tests "${explorer_scene_dir}/graph.json")
    add_executable(cluster-layout-tests tests/ClusterLayoutTests.cpp)
    target_link_libraries(cluster-layout-tests PRIVATE explorer-model)
    target_include_directories(cluster-layout-tests PRIVATE third_party)
    target_compile_options(cluster-layout-tests PRIVATE /utf-8)
    pixie_stage_runtime(cluster-layout-tests)
    add_dependencies(cluster-layout-tests explorer-tools-engine-runtime)
    add_test(NAME editable-cluster-layout COMMAND cluster-layout-tests)
    add_executable(anchor-routing-tests tests/AnchorRoutingTests.cpp)
    target_link_libraries(anchor-routing-tests PRIVATE explorer-model)
    target_compile_options(anchor-routing-tests PRIVATE /utf-8)
    pixie_stage_runtime(anchor-routing-tests)
    add_dependencies(anchor-routing-tests explorer-tools-engine-runtime)
    add_test(NAME cluster-anchor-routing COMMAND anchor-routing-tests)
    add_executable(authored-overlay-tests tests/ManualLinksTests.cpp)
    target_link_libraries(authored-overlay-tests PRIVATE explorer-model)
    target_include_directories(authored-overlay-tests PRIVATE third_party)
    target_compile_options(authored-overlay-tests PRIVATE /utf-8)
    pixie_stage_runtime(authored-overlay-tests)
    add_dependencies(authored-overlay-tests explorer-tools-engine-runtime)
    add_test(NAME authored-overlay-persistence COMMAND authored-overlay-tests "${explorer_dataset}" "${explorer_macro_map}" "${explorer_dataset_hash}")
    add_executable(constraint-tests tests/ConstraintTests.cpp)
    target_link_libraries(constraint-tests PRIVATE explorer-model)
    target_compile_options(constraint-tests PRIVATE /utf-8)
    pixie_stage_runtime(constraint-tests)
    add_dependencies(constraint-tests explorer-tools-engine-runtime)
    add_test(NAME partial-catalog-constraints COMMAND constraint-tests "${explorer_dataset}")
    add_executable(configuration-search-tests tests/ConfigurationSearchTests.cpp)
    target_link_libraries(configuration-search-tests PRIVATE explorer-model)
    target_include_directories(configuration-search-tests PRIVATE third_party)
    target_compile_options(configuration-search-tests PRIVATE /utf-8)
    pixie_stage_runtime(configuration-search-tests)
    add_dependencies(configuration-search-tests explorer-tools-engine-runtime)
    add_test(NAME implicit-configuration-search COMMAND configuration-search-tests "${explorer_dataset}")
    add_executable(scene25-tests tests/SceneApiTests.cpp)
    target_link_libraries(scene25-tests PRIVATE explorer-model Pixie::Runtime)
    target_compile_options(scene25-tests PRIVATE /utf-8)
    pixie_stage_runtime(scene25-tests)
    add_dependencies(scene25-tests explorer-scene-data explorer-tools-engine-runtime)
    add_test(NAME experimental-scene-model COMMAND scene25-tests "${explorer_scene_dir}" "${explorer_dataset}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/scene25")
    set(weighted_pilot "${catgirls_workspace}/Evidence/GraphEngine/Calibration/NativePilot/native-pilot.json")
    file(STRINGS "${CATGIRL_ENGINE_SDK_ROOT}/include/CatgirlEngine/CatgirlEngine.h"
        weighted_rank_operation REGEX "^#define CGE_SCENE_WEIGHTED_RANK ")
    if(weighted_rank_operation AND EXISTS "${weighted_pilot}")
        add_test(NAME weighted-pilot-replay COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/WeightedReplay.py" "$<TARGET_FILE:CatgirlsCalibrator>"
            "${weighted_pilot}" "${explorer_scene_dir}" "${engine_manifest}")
    endif()
endif()
