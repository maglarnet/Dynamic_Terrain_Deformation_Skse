cmake_minimum_required(VERSION 3.21)

project(NMN_DeformableTerrain VERSION 1.4.0 LANGUAGES CXX)

option(ENABLE_SKYRIM_SE "Build Skyrim SE support" ON)
option(ENABLE_SKYRIM_AE "Build Skyrim AE support" ON)
option(ENABLE_SKYRIM_VR "Build experimental Skyrim VR support" ON)
set(BUILD_TESTS      OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_XBYAK ON CACHE BOOL "" FORCE)

add_subdirectory(extern/CommonLibSSE-NG CommonLibSSE EXCLUDE_FROM_ALL)
add_subdirectory(extern/minhook EXCLUDE_FROM_ALL)

add_library(${PROJECT_NAME} SHARED)

target_sources(${PROJECT_NAME} PRIVATE
    src/plugin.cpp
    src/BloodDecals.cpp
    src/ActorShapes.cpp
    src/ActorSnowHeight.cpp
    src/AuthoredSnow.cpp
    src/Clipmap.cpp
    src/Globals.cpp
    src/HeatSources.cpp
    src/HeightCapture.cpp
    src/MagicImpacts.cpp
    src/Hooks.cpp
    src/ObjectStamps.cpp
    src/LogFile.cpp
    src/Profiler.cpp
    src/ShaderPack.cpp
    src/ShaderReflection.cpp
    src/ShaderRegistry.cpp
    src/SceneCapture.cpp
    src/Shelter.cpp
    src/SnowCoverage.cpp
    src/SnowSparkle.cpp
    src/SnowSurface.cpp
    src/SnowView.cpp
    src/SurfaceProfiles.cpp
    src/Settings.cpp
    src/SettingsMenu.cpp
    src/SurfaceTypes.cpp
    src/Tessellation.cpp
    src/Weather.cpp
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_precompile_headers(${PROJECT_NAME} PRIVATE include/PCH.h)

option(TERRAIN_PROFILE_SYMBOLS "Emit PDB symbols without changing Release optimization" OFF)
if(MSVC AND TERRAIN_PROFILE_SYMBOLS)
    target_compile_options(${PROJECT_NAME} PRIVATE /Zi)
    target_link_options(${PROJECT_NAME} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /INCREMENTAL:NO)
endif()

find_package(directxtk CONFIG REQUIRED)

target_link_libraries(${PROJECT_NAME} PRIVATE
    CommonLibSSE
    minhook
    Microsoft::DirectXTK
    d3d11.lib
    d3dcompiler.lib
    dxgi.lib
    dxguid.lib
)

if(MSVC AND ENABLE_SKYRIM_VR)
    target_link_libraries(${PROJECT_NAME} PRIVATE delayimp.lib)
    target_link_options(${PROJECT_NAME} PRIVATE /DELAYLOAD:openvr_api.dll)
endif()

option(BUILD_OFFLINE_TOOLS "Build the offline shader generator" ON)

if(BUILD_OFFLINE_TOOLS)
    add_executable(AuthoredSnowTest tools/offline/AuthoredSnowTest.cpp)
    target_include_directories(AuthoredSnowTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(AuthoredSnowTest PRIVATE cxx_std_23)
    target_link_libraries(AuthoredSnowTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(TerrainDepthInteropTest tools/offline/TerrainDepthInteropTest.cpp)
    target_include_directories(TerrainDepthInteropTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(TerrainDepthInteropTest PRIVATE cxx_std_23)
    target_link_libraries(TerrainDepthInteropTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(ShaderGen tools/offline/ShaderGen.cpp)

    target_include_directories(ShaderGen PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/offline
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_compile_features(ShaderGen PRIVATE cxx_std_23)
    target_link_libraries(ShaderGen PRIVATE d3d11.lib d3dcompiler.lib dxguid.lib)

    add_executable(ShaderRegistryTest tools/offline/ShaderRegistryTest.cpp)
    target_include_directories(ShaderRegistryTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/offline
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_features(ShaderRegistryTest PRIVATE cxx_std_23)
    target_link_libraries(ShaderRegistryTest PRIVATE minhook d3d11.lib d3dcompiler.lib dxguid.lib)

    add_executable(SnowHeightMapTest tools/offline/SnowHeightMapTest.cpp src/HeightCapture.cpp)
    target_include_directories(SnowHeightMapTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(SnowHeightMapTest PRIVATE cxx_std_23)
    target_link_libraries(SnowHeightMapTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(SettingsPageTest tools/offline/SettingsPageTest.cpp)
    target_include_directories(SettingsPageTest PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/offline
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_features(SettingsPageTest PRIVATE cxx_std_23)
    target_link_libraries(SettingsPageTest PRIVATE d3d11.lib d3dcompiler.lib dxguid.lib)
    target_compile_definitions(SettingsPageTest PRIVATE SHIPPED_INI="${CMAKE_CURRENT_SOURCE_DIR}/dist/NMN_DeformableTerrain.ini")

    find_package(spdlog CONFIG REQUIRED)
    add_executable(LogSinkTest tools/offline/LogSinkTest.cpp)
    target_include_directories(LogSinkTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(LogSinkTest PRIVATE cxx_std_23)
    target_link_libraries(LogSinkTest PRIVATE spdlog::spdlog)

    add_executable(PendingStateTest tools/offline/PendingStateTest.cpp)
    target_include_directories(PendingStateTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(PendingStateTest PRIVATE cxx_std_23)
    target_link_libraries(PendingStateTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(StampSurfaceTest tools/offline/StampSurfaceTest.cpp)
    add_executable(TerrainProcessingGuardTest tools/offline/TerrainProcessingGuardTest.cpp)
    target_include_directories(TerrainProcessingGuardTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(TerrainProcessingGuardTest PRIVATE cxx_std_23)
    target_link_libraries(TerrainProcessingGuardTest PRIVATE d3d11.lib d3dcompiler.lib)
    target_include_directories(StampSurfaceTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(StampSurfaceTest PRIVATE cxx_std_23)
    target_link_libraries(StampSurfaceTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(LandscapeSamplingTest EXCLUDE_FROM_ALL tools/offline/LandscapeSamplingTest.cpp)
    target_compile_features(LandscapeSamplingTest PRIVATE cxx_std_23)
    target_link_libraries(LandscapeSamplingTest PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(ClipmapCSBench EXCLUDE_FROM_ALL tools/offline/ClipmapCSBench.cpp)
    target_include_directories(ClipmapCSBench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(ClipmapCSBench PRIVATE cxx_std_23)
    target_link_libraries(ClipmapCSBench PRIVATE d3d11.lib d3dcompiler.lib)

    add_executable(RoutingBench tools/offline/RoutingBench.cpp)
    target_include_directories(RoutingBench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(RoutingBench PRIVATE cxx_std_23)

    add_executable(ActorGatherBench tools/offline/ActorGatherBench.cpp)
    target_include_directories(ActorGatherBench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(ActorGatherBench PRIVATE cxx_std_23)

    add_executable(CoverageQueueBench tools/offline/CoverageQueueBench.cpp)
    target_include_directories(CoverageQueueBench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(CoverageQueueBench PRIVATE cxx_std_23)
endif()

if(DEFINED ENV{SKYRIM_FOLDER} AND IS_DIRECTORY "$ENV{SKYRIM_FOLDER}/Data")
    set(OUTPUT_FOLDER "$ENV{SKYRIM_FOLDER}/Data")
endif()

if(DEFINED OUTPUT_FOLDER)
    set(DLL_FOLDER "${OUTPUT_FOLDER}/SKSE/Plugins")
    message(STATUS "SKSE plugin output folder: ${DLL_FOLDER}")

    add_custom_command(
        TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${DLL_FOLDER}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:${PROJECT_NAME}>"
                "${DLL_FOLDER}/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
        VERBATIM
    )

    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_custom_command(
            TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "$<TARGET_PDB_FILE:${PROJECT_NAME}>"
                    "${DLL_FOLDER}/$<TARGET_PDB_FILE_NAME:${PROJECT_NAME}>"
            VERBATIM
        )
    endif()
endif()
