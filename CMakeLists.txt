cmake_minimum_required(VERSION 3.24)

project(CCEDA VERSION 0.2.0 LANGUAGES C CXX)

if(MSVC AND CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_CONFIGURATION_TYPES "Release;RelWithDebInfo" CACHE STRING "Supported configurations" FORCE)
endif()

set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO RelWithDebInfo Release)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

include(CTest)

if(DEFINED ENV{CCEDA_QT_ROOT} AND NOT "$ENV{CCEDA_QT_ROOT}" STREQUAL "")
    set(_cceda_default_qt_root "$ENV{CCEDA_QT_ROOT}")
else()
    set(_cceda_default_qt_root "E:/Qt/6.8.3/msvc2022_64")
endif()
set(CCEDA_QT_ROOT
    "${_cceda_default_qt_root}"
    CACHE PATH "Qt kit root (override via CCEDA_QT_ROOT env var, -DCCEDA_QT_ROOT, or CMakeUserPresets.json)")

if(DEFINED ENV{OpenCASCADE_DIR} AND NOT "$ENV{OpenCASCADE_DIR}" STREQUAL "")
    set(_cceda_default_occt_dir "$ENV{OpenCASCADE_DIR}")
elseif(DEFINED ENV{CCEDA_OCCT_ROOT} AND NOT "$ENV{CCEDA_OCCT_ROOT}" STREQUAL "")
    if(EXISTS "$ENV{CCEDA_OCCT_ROOT}/OpenCASCADEConfig.cmake")
        set(_cceda_default_occt_dir "$ENV{CCEDA_OCCT_ROOT}")
    else()
        set(_cceda_default_occt_dir "$ENV{CCEDA_OCCT_ROOT}/cmake")
    endif()
else()
    set(_cceda_default_occt_dir "D:/Projects/OpenCASCADE-8.0.0/install/cmake")
endif()
set(OpenCASCADE_DIR
    "${_cceda_default_occt_dir}"
    CACHE PATH "Directory containing OpenCASCADEConfig.cmake (override via OpenCASCADE_DIR/CCEDA_OCCT_ROOT env var, -DOpenCASCADE_DIR, or CMakeUserPresets.json)")

if(DEFINED ENV{CCEDA_GMSH_ROOT} AND NOT "$ENV{CCEDA_GMSH_ROOT}" STREQUAL "")
    set(_cceda_default_gmsh_root "$ENV{CCEDA_GMSH_ROOT}")
else()
    set(_cceda_default_gmsh_root "D:/Projects/gmsh/install")
endif()
set(CCEDA_GMSH_ROOT
    "${_cceda_default_gmsh_root}"
    CACHE PATH "Gmsh SDK installation root (override via CCEDA_GMSH_ROOT env var, -DCCEDA_GMSH_ROOT, or CMakeUserPresets.json)")

if(DEFINED ENV{CCEDA_GMSH_EXECUTABLE} AND NOT "$ENV{CCEDA_GMSH_EXECUTABLE}" STREQUAL "")
    set(_cceda_default_gmsh_executable "$ENV{CCEDA_GMSH_EXECUTABLE}")
else()
    set(_cceda_default_gmsh_executable "${CCEDA_GMSH_ROOT}/bin/gmsh.exe")
endif()
set(CCEDA_GMSH_EXECUTABLE
    "${_cceda_default_gmsh_executable}"
    CACHE FILEPATH "Gmsh executable used by exporter readback tests (override via CCEDA_GMSH_EXECUTABLE env var, -DCCEDA_GMSH_EXECUTABLE, or CMakeUserPresets.json)")

find_path(CCEDA_GMSH_INCLUDE_DIR
    NAMES gmsh.h
    HINTS "${CCEDA_GMSH_ROOT}/include"
    NO_DEFAULT_PATH
    REQUIRED)
find_library(CCEDA_GMSH_SDK_LIBRARY
    NAMES gmsh.dll.lib gmsh
    HINTS "${CCEDA_GMSH_ROOT}/lib"
    NO_DEFAULT_PATH
    REQUIRED)
find_file(CCEDA_GMSH_SDK_DLL
    NAMES gmsh.dll
    HINTS "${CCEDA_GMSH_ROOT}/lib" "${CCEDA_GMSH_ROOT}/bin"
    NO_DEFAULT_PATH
    REQUIRED)

list(PREPEND CMAKE_PREFIX_PATH "${CCEDA_QT_ROOT}")
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Widgets Concurrent LinguistTools)
find_package(OpenCASCADE CONFIG REQUIRED COMPONENTS
    FoundationClasses
    ModelingData
    ModelingAlgorithms
    Visualization
    ApplicationFramework
    DataExchange)

# OpenCASCADE ships Release-only compile definitions ($<$<CONFIG:Release>:...>);
# mirror them for RelWithDebInfo so OCCT/Windows headers compile identically while
# linking the same Release CRT (/MD) and emitting .pdb debug symbols.
get_directory_property(_cceda_occt_dir_defs COMPILE_DEFINITIONS)
foreach(_cceda_def IN LISTS _cceda_occt_dir_defs)
    if(_cceda_def MATCHES "^\\$<\\$<CONFIG:Release>:(.+)>$")
        set_property(DIRECTORY APPEND PROPERTY COMPILE_DEFINITIONS
            "$<$<CONFIG:RelWithDebInfo>:${CMAKE_MATCH_1}>")
    endif()
endforeach()

if(DEFINED ENV{CCEDA_TEST_STEP_FILE} AND NOT "$ENV{CCEDA_TEST_STEP_FILE}" STREQUAL "")
    set(_cceda_default_test_step_file "$ENV{CCEDA_TEST_STEP_FILE}")
elseif(DEFINED OpenCASCADE_INSTALL_PREFIX AND EXISTS "${OpenCASCADE_INSTALL_PREFIX}/data/step/screw.step")
    set(_cceda_default_test_step_file "${OpenCASCADE_INSTALL_PREFIX}/data/step/screw.step")
else()
    set(_cceda_default_test_step_file "D:/Projects/OpenCASCADE-8.0.0/install/data/step/screw.step")
endif()
set(CCEDA_TEST_STEP_FILE
    "${_cceda_default_test_step_file}"
    CACHE FILEPATH "Sample STEP file used by geometry and meshing integration tests (override via CCEDA_TEST_STEP_FILE env var or CMakeUserPresets.json)")

qt_standard_project_setup()

add_library(cceda_domain STATIC
    src/domain/ProjectState.cpp
    src/domain/MeshModel.cpp
    src/domain/MeshConstraint.h
    src/domain/MeshExportSettings.h
    src/domain/MeshGenerationSettings.h
    src/domain/MeshOptimizationSettings.h
    src/domain/MeshTaskHistory.h
    src/domain/MeshingResourceLimits.h
    src/domain/MeshingValidationGate.h)
target_include_directories(cceda_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_library(cceda_mesh_quality STATIC
    src/mesh_quality/MeshQuality.cpp
    src/mesh_quality/MeshQuality.h
    src/mesh_quality/MeshQualityColoring.cpp
    src/mesh_quality/MeshQualityColoring.h)
target_include_directories(cceda_mesh_quality
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_quality PUBLIC cceda_domain)

add_library(cceda_mesh_optimizer STATIC
    src/mesh_optimizer/NativeTetrahedralOptimizer.cpp
    src/mesh_optimizer/NativeTetrahedralOptimizer.h)
target_include_directories(cceda_mesh_optimizer
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_optimizer PUBLIC cceda_domain)

add_library(cceda_project_settings STATIC
    src/persistence/MeshConstraintsJson.cpp
    src/persistence/MeshConstraintsJson.h
    src/persistence/MeshNamedGroupsJson.cpp
    src/persistence/MeshNamedGroupsJson.h
    src/persistence/MeshSettingsJson.cpp
    src/persistence/MeshSettingsJson.h
    src/persistence/MeshTaskHistoryJson.cpp
    src/persistence/MeshTaskHistoryJson.h
    src/persistence/ProjectManifestJson.cpp
    src/persistence/ProjectManifestJson.h)
target_link_libraries(cceda_project_settings PUBLIC Qt6::Core cceda_domain)

add_library(cceda_project_resources STATIC
    src/persistence/ProjectResourceVerification.cpp
    src/persistence/ProjectResourceVerification.h)
target_link_libraries(cceda_project_resources PUBLIC cceda_project_settings)
if(MSVC)
    target_compile_options(cceda_project_settings PRIVATE /utf-8 /W4)
    target_compile_options(cceda_project_resources PRIVATE /utf-8 /W4)
endif()
set_target_properties(cceda_project_settings cceda_project_resources PROPERTIES FOLDER "Libraries")

add_library(cceda_miniz STATIC
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c)
target_include_directories(cceda_miniz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz")
target_compile_definitions(cceda_miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
set_target_properties(cceda_miniz PROPERTIES AUTOMOC OFF AUTOUIC OFF FOLDER "Third Party")

add_library(cceda_project_zip STATIC
    src/persistence/ProjectZipArchive.cpp
    src/persistence/ProjectZipArchive.h)
target_link_libraries(cceda_project_zip PUBLIC cceda_project_resources PRIVATE cceda_miniz)
set_target_properties(cceda_project_zip PROPERTIES FOLDER "Libraries")
if(MSVC)
    target_compile_options(cceda_project_zip PRIVATE /utf-8 /W4)
endif()

add_library(cceda_mesh_gmsh STATIC
    src/meshing/GmshMsh41Reader.cpp
    src/meshing/GmshMsh41Reader.h
    src/meshing/GmshMsh41Writer.cpp
    src/meshing/GmshMsh41Writer.h)
target_include_directories(cceda_mesh_gmsh PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_gmsh PUBLIC cceda_domain)

add_library(cceda_mesh_export_gmsh STATIC
    src/meshing/GmshMsh41MeshExporter.cpp
    src/meshing/GmshMsh41MeshExporter.h
    src/meshing/MeshExportHelpers.h)
target_include_directories(cceda_mesh_export_gmsh
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_export_gmsh
    PUBLIC cceda_application
    PRIVATE Qt6::Core)

add_library(cceda_mesh_export_vtk STATIC
    src/meshing/VtkVtuMeshExporter.cpp
    src/meshing/VtkVtuMeshExporter.h
    src/meshing/MeshExportHelpers.h)
target_include_directories(cceda_mesh_export_vtk
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_export_vtk
    PUBLIC cceda_application
    PRIVATE Qt6::Core)

add_library(cceda_mesh_export_abaqus STATIC
    src/meshing/AbaqusInpMeshExporter.cpp
    src/meshing/AbaqusInpMeshExporter.h
    src/meshing/MeshExportHelpers.h)
target_include_directories(cceda_mesh_export_abaqus
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_export_abaqus
    PUBLIC cceda_application
    PRIVATE Qt6::Core)

add_library(cceda_mesh_codec STATIC
    src/meshing/MeshBinaryCodec.cpp
    src/meshing/MeshBinaryCodec.h
    src/meshing/MeshBinaryCodecInternal.h
    src/meshing/MeshBinaryReader.cpp)
target_include_directories(cceda_mesh_codec PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_codec PUBLIC cceda_domain)

add_library(cceda_mesh_quality_json STATIC
    src/meshing/MeshQualityJson.cpp
    src/meshing/MeshQualityJson.h)
target_include_directories(cceda_mesh_quality_json
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_mesh_quality_json
    PUBLIC Qt6::Core cceda_mesh_quality)

add_library(cceda_project_quality STATIC
    src/persistence/ProjectMeshQuality.cpp
    src/persistence/ProjectMeshQuality.h
    src/persistence/QualityColoringJson.cpp
    src/persistence/QualityColoringJson.h)
target_link_libraries(cceda_project_quality PUBLIC cceda_mesh_quality_json)

add_library(cceda_meshing_protocol STATIC
    src/meshing/GeometryMap.cpp
    src/meshing/GeometryMap.h
    src/meshing/MeshConstraintProtocol.cpp
    src/meshing/MeshConstraintProtocol.h)
target_include_directories(cceda_meshing_protocol PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_meshing_protocol PUBLIC Qt6::Core cceda_domain)

add_library(cceda_meshing_worker_client STATIC
    src/meshing/GmshExecutableJobWorkspace.cpp
    src/meshing/GmshExecutableJobWorkspace.h
    src/meshing/GmshWorkerClient.cpp
    src/meshing/GmshWorkerClient.h)
target_include_directories(cceda_meshing_worker_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_meshing_worker_client
    PUBLIC Qt6::Core cceda_domain
    PRIVATE cceda_meshing_protocol)

add_library(cceda_application STATIC
    src/application/AcceptedMeshQuality.cpp
    src/application/CompositeMeshExporter.cpp
    src/application/CompositeMeshExporter.h
    src/application/IMeshExporter.h
    src/application/IStagedFilePublisher.h
    src/application/MeshExportJobController.cpp
    src/application/MeshExportJobController.h
    src/application/MeshExportTransaction.cpp
    src/application/MeshExportTransaction.h
    src/application/MeshingArtifactVerifier.cpp
    src/application/MeshingJobController.cpp
    src/application/MeshingJobController.h
    src/application/MeshingJobControllerInternal.h
    src/application/MeshingOptimizationVerifier.cpp
    src/application/WorkerMeshArtifactValidator.cpp
    src/application/WorkerMeshArtifactValidator.h)
target_include_directories(cceda_application PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_application
    PUBLIC Qt6::Core cceda_domain cceda_mesh_codec cceda_mesh_quality
    PRIVATE Qt6::Concurrent cceda_meshing_worker_client
        cceda_meshing_protocol cceda_mesh_quality_json)

add_library(cceda_project_package STATIC
    src/persistence/ProjectPackage.cpp
    src/persistence/ProjectPackageCodecs.cpp
    src/persistence/ProjectPackageInternal.h
    src/persistence/ProjectPackageResources.cpp)
target_link_libraries(cceda_project_package PUBLIC cceda_application cceda_project_settings
    PRIVATE cceda_project_zip cceda_project_quality)
set_target_properties(cceda_project_package PROPERTIES FOLDER "Libraries")
if(MSVC)
    target_compile_options(cceda_project_package PRIVATE /utf-8 /W4)
endif()

add_library(cceda_platform_windows STATIC
    src/platform/WindowsStagedFilePublisher.cpp
    src/platform/WindowsStagedFilePublisher.h)
target_include_directories(cceda_platform_windows
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_platform_windows PUBLIC cceda_application)

add_library(cceda_geometry_occ STATIC
    src/geometry/OccGeometryHealingService.cpp
    src/geometry/OccGeometryQueryService.cpp
    src/geometry/OccGeometryRepository.cpp
    src/geometry/OccGeometryService.cpp
    src/geometry/OccGeometryValidationService.cpp
    src/geometry/OccGeometrySnapshotService.cpp
    src/geometry/OccXcafHelpers.cpp)
target_include_directories(cceda_geometry_occ PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_geometry_occ
    PUBLIC cceda_domain
    PRIVATE Qt6::Core TKDESTEP TKBinXCAF TKXCAF TKVCAF TKCAF TKLCAF TKCDF TKBRep TKTopAlgo TKMesh TKShHealing TKBO TKBool TKG3d TKGeomBase TKMath TKernel)
set_property(TARGET cceda_geometry_occ PROPERTY DISABLE_PRECOMPILE_HEADERS ON)

add_library(cceda_visualization_occ STATIC
    src/visualization/OccMeshTriangulation.cpp
    src/visualization/OccMeshTriangulation.h
    src/visualization/OccViewportController.cpp)
target_include_directories(cceda_visualization_occ PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_visualization_occ
    PUBLIC cceda_geometry_occ cceda_mesh_quality TKOpenGl TKV3d TKService TKMesh TKBRep)
set_property(TARGET cceda_visualization_occ PROPERTY DISABLE_PRECOMPILE_HEADERS ON)

qt_add_executable(cceda_gmsh_worker
    src/meshing/GmshExecutableWorker.cpp
    src/meshing/GmshWorkerGenerationJob.cpp
    src/meshing/GmshWorkerInternal.h
    src/meshing/GmshWorkerOptimizationJob.cpp
    src/meshing/GmshWorkerProtocol.cpp
    src/meshing/GmshWorkerSizeFields.cpp)
target_include_directories(cceda_gmsh_worker PRIVATE
    "${CCEDA_GMSH_INCLUDE_DIR}")
target_compile_definitions(cceda_gmsh_worker PRIVATE GMSH_DLL)
target_link_libraries(cceda_gmsh_worker PRIVATE
    Qt6::Core
    cceda_mesh_codec
    cceda_mesh_quality_json
    cceda_meshing_protocol
    "${CCEDA_GMSH_SDK_LIBRARY}")
if(WIN32)
    target_link_libraries(cceda_gmsh_worker PRIVATE Psapi)
endif()
set_target_properties(cceda_gmsh_worker PROPERTIES
    WIN32_EXECUTABLE FALSE
    DISABLE_PRECOMPILE_HEADERS ON)
add_custom_command(TARGET cceda_gmsh_worker POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CCEDA_GMSH_SDK_DLL}"
            "$<TARGET_FILE_DIR:cceda_gmsh_worker>"
    COMMENT "Copying Gmsh SDK runtime DLL for isolated worker")

qt_add_executable(cceda_native_worker
    src/meshing/NativeOptimizerWorker.cpp
    src/meshing/GmshWorkerProtocol.cpp
    src/meshing/GmshWorkerInternal.h)
target_link_libraries(cceda_native_worker PRIVATE
    Qt6::Core
    cceda_mesh_codec
    cceda_mesh_quality_json
    cceda_mesh_optimizer
    cceda_meshing_protocol)
if(WIN32)
    target_link_libraries(cceda_native_worker PRIVATE Psapi)
endif()
set_target_properties(cceda_native_worker PROPERTIES
    WIN32_EXECUTABLE FALSE
    DISABLE_PRECOMPILE_HEADERS ON)

add_library(cceda_ui_widgets STATIC
    src/ui/GeometryTreeModel.cpp
    src/ui/GeometryTreeModel.h
    src/ui/GeometryValidationPanel.cpp
    src/ui/GeometryValidationPanel.h
    src/ui/MeshingTaskPanel.cpp
    src/ui/MeshingTaskPanelConstraints.cpp
    src/ui/MeshingTaskPanelPresentation.cpp
    src/ui/MeshingTaskPanel.h
    src/ui/NamedGroupsPanel.cpp
    src/ui/NamedGroupsPanel.h
    src/ui/QualityInspectionPanel.cpp
    src/ui/QualityInspectionPanelPresentation.cpp
    src/ui/QualityInspectionPanelColoring.cpp
    src/ui/QualityInspectionPanel.h)
target_include_directories(cceda_ui_widgets
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(cceda_ui_widgets
    PUBLIC Qt6::Widgets cceda_application
    PRIVATE Qt6::Concurrent)
set_property(TARGET cceda_ui_widgets
    PROPERTY DISABLE_PRECOMPILE_HEADERS ON)

qt_add_executable(CCEDA
    src/ui/main.cpp
    src/ui/MainWindow.cpp
    src/ui/MainWindowHealing.cpp
    src/ui/MainWindowMeshExport.cpp
    src/ui/MainWindowMeshing.cpp
    src/ui/MainWindowProject.cpp
    src/ui/MainWindow.h
    src/ui/OccViewportWidget.cpp
    src/ui/OccViewportWidget.h)
target_link_libraries(CCEDA PRIVATE
    Qt6::Widgets
    Qt6::Concurrent
    cceda_ui_widgets
    cceda_domain
    cceda_geometry_occ
    cceda_mesh_export_gmsh
    cceda_mesh_export_vtk
    cceda_mesh_export_abaqus
    cceda_platform_windows
    cceda_project_package
    cceda_visualization_occ)
target_compile_definitions(CCEDA PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    CCEDA_OCC_RESOURCE_DIR=L\"${OpenCASCADE_RESOURCE_DIR}\"
    CCEDA_GMSH_EXECUTABLE_PATH=L\"${CCEDA_GMSH_EXECUTABLE}\")
add_dependencies(CCEDA cceda_gmsh_worker cceda_native_worker)
set_target_properties(CCEDA PROPERTIES
    WIN32_EXECUTABLE TRUE
    DISABLE_PRECOMPILE_HEADERS ON
    VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:CCEDA>"
    VS_DEBUGGER_ENVIRONMENT "PATH=${OpenCASCADE_BINARY_DIR};${CCEDA_QT_ROOT}/bin;%PATH%")

if(MSVC)
    foreach(target cceda_domain cceda_mesh_quality cceda_mesh_optimizer cceda_mesh_quality_json cceda_mesh_gmsh cceda_mesh_export_gmsh cceda_mesh_export_vtk cceda_mesh_export_abaqus cceda_mesh_codec cceda_meshing_protocol cceda_meshing_worker_client cceda_application cceda_platform_windows cceda_geometry_occ cceda_visualization_occ cceda_ui_widgets cceda_gmsh_worker cceda_native_worker CCEDA)
        target_compile_options(${target} PRIVATE /utf-8 /W4)
    endforeach()
endif()

file(GLOB OCCT_RUNTIME_DLLS CONFIGURE_DEPENDS "${OpenCASCADE_BINARY_DIR}/*.dll")
add_custom_command(TARGET CCEDA POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${OCCT_RUNTIME_DLLS}
            "$<TARGET_FILE_DIR:CCEDA>"
    COMMAND_EXPAND_LISTS
    COMMENT "Copying Open CASCADE runtime DLLs")

find_program(WINDEPLOYQT_EXECUTABLE
    NAMES windeployqt
    HINTS "${CCEDA_QT_ROOT}/bin"
    NO_DEFAULT_PATH
    REQUIRED)
add_custom_command(TARGET CCEDA POST_BUILD
    COMMAND "${WINDEPLOYQT_EXECUTABLE}"
            --release
            --no-translations
            --no-compiler-runtime
            "$<TARGET_FILE:CCEDA>"
    COMMENT "Deploying Qt runtime")

qt_add_translations(CCEDA
    SOURCE_TARGETS CCEDA cceda_ui_widgets cceda_project_package
    TS_FILES translations/cceda_zh_CN.ts
    LUPDATE_TARGET cceda_lupdate
    LRELEASE_TARGET cceda_lrelease
    LUPDATE_OPTIONS -source-language en_US -target-language zh_CN
    QM_FILES_OUTPUT_VARIABLE CCEDA_QM_FILES)
add_dependencies(CCEDA cceda_lrelease)

add_custom_command(TARGET CCEDA POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CCEDA_QM_FILES}
            "$<TARGET_FILE_DIR:CCEDA>"
    COMMAND_EXPAND_LISTS
    COMMENT "Deploying CCEDA translation files")

if(EXISTS "${CCEDA_QT_ROOT}/translations/qtbase_zh_CN.qm")
    add_custom_command(TARGET CCEDA POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CCEDA_QT_ROOT}/translations/qtbase_zh_CN.qm"
                "$<TARGET_FILE_DIR:CCEDA>"
        COMMENT "Deploying Qt base Simplified Chinese translation")
endif()

add_custom_command(TARGET CCEDA POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
            "$<TARGET_FILE_DIR:CCEDA>"
    COMMENT "Deploying third-party component and license inventory")

set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT CCEDA)
set_target_properties(
    cceda_domain
    cceda_mesh_quality
    cceda_mesh_optimizer
    cceda_mesh_gmsh
    cceda_mesh_export_gmsh
    cceda_mesh_export_vtk
    cceda_mesh_export_abaqus
    cceda_mesh_quality_json
    cceda_mesh_codec
    cceda_meshing_protocol
    cceda_meshing_worker_client
    cceda_application
    cceda_platform_windows
    cceda_geometry_occ
    cceda_visualization_occ
    cceda_ui_widgets
    PROPERTIES
    FOLDER "Libraries")

if(BUILD_TESTING)
    add_executable(cceda_geometry_tree_model_tests
        tests/GeometryTreeModelTests.cpp)
    target_link_libraries(cceda_geometry_tree_model_tests PRIVATE cceda_ui_widgets)
    add_test(NAME ui.geometry_tree_model COMMAND cceda_geometry_tree_model_tests)
    set_tests_properties(ui.geometry_tree_model PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_geometry_validation_panel_tests
        tests/GeometryValidationPanelTests.cpp)
    target_link_libraries(cceda_geometry_validation_panel_tests PRIVATE cceda_ui_widgets)
    add_test(NAME ui.geometry_validation_panel COMMAND cceda_geometry_validation_panel_tests)
    set_tests_properties(ui.geometry_validation_panel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_i18n_tests
        tests/I18nTests.cpp)
    target_include_directories(cceda_i18n_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(cceda_i18n_tests PRIVATE
        Qt6::Widgets
        cceda_ui_widgets)
    add_dependencies(cceda_i18n_tests CCEDA)
    add_test(NAME ui.i18n
        COMMAND cceda_i18n_tests "$<TARGET_FILE_DIR:CCEDA>")
    set_tests_properties(ui.i18n PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_occ_mesh_triangulation_tests
        tests/OccMeshTriangulationTests.cpp)
    target_link_libraries(cceda_occ_mesh_triangulation_tests PRIVATE
        cceda_visualization_occ)
    set_property(TARGET cceda_occ_mesh_triangulation_tests
        PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(
        NAME visualization.occ_mesh_triangulation
        COMMAND cceda_occ_mesh_triangulation_tests)

    add_executable(cceda_viewport_widget_tests
        tests/OccViewportWidgetTests.cpp
        src/ui/OccViewportWidget.cpp
        src/ui/OccViewportWidget.h)
    target_include_directories(cceda_viewport_widget_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(cceda_viewport_widget_tests PRIVATE
        Qt6::Widgets)
    add_test(
        NAME ui.viewport_widget
        COMMAND cceda_viewport_widget_tests)
    set_tests_properties(ui.viewport_widget PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_meshing_task_panel_tests
        tests/MeshingTaskPanelTests.cpp)
    target_include_directories(cceda_meshing_task_panel_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(cceda_meshing_task_panel_tests PRIVATE
        Qt6::Widgets
        cceda_ui_widgets)
    add_test(
        NAME ui.meshing_task_panel
        COMMAND cceda_meshing_task_panel_tests)
    set_tests_properties(ui.meshing_task_panel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_quality_inspection_panel_tests
        tests/QualityInspectionPanelTests.cpp)
    target_include_directories(cceda_quality_inspection_panel_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(cceda_quality_inspection_panel_tests PRIVATE
        Qt6::Widgets
        cceda_ui_widgets)
    add_test(
        NAME ui.quality_inspection_panel
        COMMAND cceda_quality_inspection_panel_tests)
    set_tests_properties(ui.quality_inspection_panel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_named_groups_panel_tests
        tests/NamedGroupsPanelTests.cpp)
    target_include_directories(cceda_named_groups_panel_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(cceda_named_groups_panel_tests PRIVATE
        Qt6::Widgets
        cceda_ui_widgets)
    add_test(
        NAME ui.named_groups_panel
        COMMAND cceda_named_groups_panel_tests)
    set_tests_properties(ui.named_groups_panel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=${CCEDA_QT_ROOT}/plugins"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_meshing_worker_tests
        tests/MeshingWorkerTests.cpp)
    target_link_libraries(cceda_meshing_worker_tests PRIVATE
        Qt6::Core
        cceda_mesh_codec
        cceda_meshing_worker_client
        cceda_mesh_quality_json
        cceda_geometry_occ
        TKBO
        TKTopAlgo
        TKBRep
        TKPrim)
    set_property(TARGET cceda_meshing_worker_tests
        PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_dependencies(cceda_meshing_worker_tests cceda_gmsh_worker)
    add_test(
        NAME meshing.worker_process
        COMMAND cceda_meshing_worker_tests
                $<TARGET_FILE:cceda_gmsh_worker>
                ${CCEDA_GMSH_EXECUTABLE}
                "${CCEDA_TEST_STEP_FILE}")
    set_tests_properties(meshing.worker_process PROPERTIES
        TIMEOUT 45
        LABELS "integration;meshing"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_domain_tests tests/ProjectStateTests.cpp)
    target_link_libraries(cceda_domain_tests PRIVATE cceda_domain)
    add_test(NAME domain.project_state COMMAND cceda_domain_tests)

    add_executable(cceda_mesh_model_tests tests/MeshModelTests.cpp)
    target_link_libraries(cceda_mesh_model_tests PRIVATE cceda_domain)
    add_test(NAME domain.mesh_model COMMAND cceda_mesh_model_tests)

    add_executable(cceda_mesh_export_settings_tests
        tests/MeshExportSettingsTests.cpp)
    target_link_libraries(cceda_mesh_export_settings_tests PRIVATE cceda_domain)
    add_test(NAME domain.mesh_export_settings
        COMMAND cceda_mesh_export_settings_tests)

    add_executable(cceda_mesh_optimization_settings_tests
        tests/MeshOptimizationSettingsTests.cpp)
    target_link_libraries(cceda_mesh_optimization_settings_tests PRIVATE cceda_domain)
    add_test(NAME domain.mesh_optimization_settings
        COMMAND cceda_mesh_optimization_settings_tests)

    add_executable(cceda_meshing_validation_gate_tests
        tests/MeshingValidationGateTests.cpp)
    target_link_libraries(cceda_meshing_validation_gate_tests PRIVATE cceda_domain)
    add_test(NAME domain.meshing_validation_gate
        COMMAND cceda_meshing_validation_gate_tests)

    add_executable(cceda_mesh_constraint_tests
        tests/MeshConstraintTests.cpp)
    target_link_libraries(cceda_mesh_constraint_tests PRIVATE cceda_domain)
    add_test(NAME domain.mesh_constraint
        COMMAND cceda_mesh_constraint_tests)

    add_executable(cceda_mesh_named_group_tests
        tests/MeshNamedGroupTests.cpp)
    target_link_libraries(cceda_mesh_named_group_tests PRIVATE cceda_domain)
    add_test(NAME domain.mesh_named_group
        COMMAND cceda_mesh_named_group_tests)

    add_executable(cceda_mesh_exporter_contract_tests
        tests/MeshExporterContractTests.cpp)
    target_link_libraries(cceda_mesh_exporter_contract_tests PRIVATE
        cceda_application)
    add_test(NAME application.mesh_exporter_contract
        COMMAND cceda_mesh_exporter_contract_tests)

    add_executable(cceda_composite_mesh_exporter_tests
        tests/CompositeMeshExporterTests.cpp)
    target_link_libraries(cceda_composite_mesh_exporter_tests PRIVATE
        cceda_application)
    add_test(NAME application.composite_mesh_exporter
        COMMAND cceda_composite_mesh_exporter_tests)
    set_tests_properties(application.composite_mesh_exporter PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_mesh_export_transaction_tests
        tests/MeshExportTransactionTests.cpp)
    target_link_libraries(cceda_mesh_export_transaction_tests PRIVATE
        cceda_application
        cceda_platform_windows)
    add_test(NAME application.mesh_export_transaction
        COMMAND cceda_mesh_export_transaction_tests)

    add_executable(cceda_mesh_export_job_controller_tests
        tests/MeshExportJobControllerTests.cpp)
    target_link_libraries(cceda_mesh_export_job_controller_tests PRIVATE
        Qt6::Core
        cceda_application
        cceda_platform_windows)
    add_test(NAME application.mesh_export_job_controller
        COMMAND cceda_mesh_export_job_controller_tests)

    add_executable(cceda_gmsh_msh41_mesh_exporter_tests
        tests/GmshMsh41MeshExporterTests.cpp)
    target_link_libraries(cceda_gmsh_msh41_mesh_exporter_tests PRIVATE
        Qt6::Core
        cceda_mesh_export_gmsh
        cceda_mesh_gmsh)
    add_test(NAME meshing.gmsh_msh41_mesh_exporter
        COMMAND cceda_gmsh_msh41_mesh_exporter_tests
                ${CCEDA_GMSH_EXECUTABLE})
    set_tests_properties(meshing.gmsh_msh41_mesh_exporter PROPERTIES
        TIMEOUT 30
        LABELS "integration;meshing")

    add_executable(cceda_vtk_vtu_mesh_exporter_tests
        tests/VtkVtuMeshExporterTests.cpp)
    target_link_libraries(cceda_vtk_vtu_mesh_exporter_tests PRIVATE
        Qt6::Core
        cceda_mesh_export_vtk)
    add_test(NAME meshing.vtk_vtu_mesh_exporter
        COMMAND cceda_vtk_vtu_mesh_exporter_tests)
    set_tests_properties(meshing.vtk_vtu_mesh_exporter PROPERTIES
        TIMEOUT 30
        LABELS "meshing"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_abaqus_inp_mesh_exporter_tests
        tests/AbaqusInpMeshExporterTests.cpp)
    target_link_libraries(cceda_abaqus_inp_mesh_exporter_tests PRIVATE
        Qt6::Core
        cceda_mesh_export_abaqus)
    add_test(NAME meshing.abaqus_inp_mesh_exporter
        COMMAND cceda_abaqus_inp_mesh_exporter_tests)
    set_tests_properties(meshing.abaqus_inp_mesh_exporter PROPERTIES
        TIMEOUT 30
        LABELS "meshing"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")

    add_executable(cceda_mesh_quality_tests
        tests/MeshQualityTests.cpp)
    target_link_libraries(cceda_mesh_quality_tests PRIVATE
        cceda_mesh_quality)
    add_test(NAME mesh.quality COMMAND cceda_mesh_quality_tests)

    add_executable(cceda_native_tetrahedral_optimizer_tests
        tests/NativeTetrahedralOptimizerTests.cpp)
    target_link_libraries(cceda_native_tetrahedral_optimizer_tests PRIVATE
        cceda_mesh_optimizer
        cceda_mesh_quality)
    add_test(NAME mesh.native_tetrahedral_optimizer
        COMMAND cceda_native_tetrahedral_optimizer_tests)

    add_executable(cceda_mesh_settings_json_tests tests/MeshSettingsJsonTests.cpp)
    target_link_libraries(cceda_mesh_settings_json_tests PRIVATE cceda_project_settings)
    add_test(NAME persistence.mesh_settings_json COMMAND cceda_mesh_settings_json_tests)

    add_executable(cceda_mesh_constraints_json_tests tests/MeshConstraintsJsonTests.cpp)
    target_link_libraries(cceda_mesh_constraints_json_tests PRIVATE cceda_project_settings)
    add_test(NAME persistence.mesh_constraints_json COMMAND cceda_mesh_constraints_json_tests)

    add_executable(cceda_mesh_named_groups_json_tests tests/MeshNamedGroupsJsonTests.cpp)
    target_link_libraries(cceda_mesh_named_groups_json_tests PRIVATE cceda_project_settings)
    add_test(NAME persistence.mesh_named_groups_json COMMAND cceda_mesh_named_groups_json_tests)

    add_executable(cceda_mesh_task_history_json_tests tests/MeshTaskHistoryJsonTests.cpp)
    target_link_libraries(cceda_mesh_task_history_json_tests PRIVATE cceda_project_settings)
    add_test(NAME persistence.mesh_task_history_json COMMAND cceda_mesh_task_history_json_tests)

    add_executable(cceda_project_quality_tests tests/ProjectMeshQualityTests.cpp)
    target_link_libraries(cceda_project_quality_tests PRIVATE cceda_project_quality cceda_mesh_codec)
    add_test(NAME persistence.mesh_quality COMMAND cceda_project_quality_tests)

    add_executable(cceda_quality_coloring_json_tests tests/QualityColoringJsonTests.cpp)
    target_link_libraries(cceda_quality_coloring_json_tests PRIVATE cceda_project_quality)
    add_test(NAME persistence.quality_coloring_json COMMAND cceda_quality_coloring_json_tests)

    add_executable(cceda_project_manifest_tests tests/ProjectManifestJsonTests.cpp)
    target_link_libraries(cceda_project_manifest_tests PRIVATE cceda_project_settings)
    add_test(NAME persistence.project_manifest COMMAND cceda_project_manifest_tests)

    add_executable(cceda_project_resource_tests tests/ProjectResourceVerificationTests.cpp)
    target_link_libraries(cceda_project_resource_tests PRIVATE cceda_project_resources)
    add_test(NAME persistence.project_resources COMMAND cceda_project_resource_tests)

    add_executable(cceda_project_zip_tests tests/ProjectZipArchiveTests.cpp)
    target_link_libraries(cceda_project_zip_tests PRIVATE cceda_project_zip cceda_miniz)
    set_target_properties(cceda_project_zip_tests PROPERTIES FOLDER "Tests")
    if(MSVC)
        target_compile_options(cceda_project_zip_tests PRIVATE /utf-8 /W4)
    endif()
    add_test(NAME persistence.project_zip COMMAND cceda_project_zip_tests)
    set_tests_properties(persistence.project_zip PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME persistence.project_zip_interop COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/ProjectZipInterop.py" $<TARGET_FILE:cceda_project_zip_tests>)
        set_tests_properties(persistence.project_zip_interop PROPERTIES TIMEOUT 30
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")
    endif()
    set_tests_properties(persistence.project_manifest persistence.project_resources PROPERTIES
        TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin")
    set_target_properties(cceda_project_manifest_tests cceda_project_resource_tests PROPERTIES FOLDER "Tests")
    if(MSVC)
        target_compile_options(cceda_project_manifest_tests PRIVATE /utf-8 /W4)
        target_compile_options(cceda_project_resource_tests PRIVATE /utf-8 /W4)
    endif()

    add_executable(cceda_mesh_quality_coloring_tests
        tests/MeshQualityColoringTests.cpp)
    target_link_libraries(cceda_mesh_quality_coloring_tests PRIVATE
        cceda_mesh_quality)
    add_test(NAME mesh.quality_coloring COMMAND cceda_mesh_quality_coloring_tests)

    add_executable(cceda_mesh_quality_json_tests
        tests/MeshQualityJsonTests.cpp)
    target_link_libraries(cceda_mesh_quality_json_tests PRIVATE
        Qt6::Core
        cceda_mesh_quality_json)
    add_test(NAME meshing.mesh_quality_json
        COMMAND cceda_mesh_quality_json_tests)

    add_executable(cceda_mesh_binary_codec_tests
        tests/MeshBinaryCodecTests.cpp)
    target_link_libraries(cceda_mesh_binary_codec_tests PRIVATE cceda_mesh_codec)
    add_test(NAME meshing.mesh_binary_codec COMMAND cceda_mesh_binary_codec_tests)

    add_executable(cceda_gmsh_msh41_reader_tests
        tests/GmshMsh41ReaderTests.cpp)
    target_link_libraries(cceda_gmsh_msh41_reader_tests PRIVATE cceda_mesh_gmsh)
    add_test(NAME meshing.gmsh_msh41_reader COMMAND cceda_gmsh_msh41_reader_tests)

    add_executable(cceda_gmsh_worker_client_tests
        tests/GmshWorkerClientTests.cpp)
    target_link_libraries(cceda_gmsh_worker_client_tests PRIVATE
        Qt6::Core
        cceda_meshing_worker_client
        cceda_geometry_occ
        TKTopAlgo
        TKBRep)
    set_property(TARGET cceda_gmsh_worker_client_tests
        PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_dependencies(cceda_gmsh_worker_client_tests cceda_gmsh_worker)
    add_test(
        NAME meshing.worker_client
        COMMAND cceda_gmsh_worker_client_tests
                $<TARGET_FILE:cceda_gmsh_worker>
                ${CCEDA_GMSH_EXECUTABLE}
                "${CCEDA_TEST_STEP_FILE}")
    set_tests_properties(meshing.worker_client PROPERTIES
        TIMEOUT 70
        LABELS "integration;meshing"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_gmsh_job_workspace_tests
        tests/GmshExecutableJobWorkspaceTests.cpp)
    target_link_libraries(cceda_gmsh_job_workspace_tests PRIVATE
        Qt6::Core
        cceda_meshing_worker_client)
    add_test(
        NAME meshing.gmsh_job_workspace
        COMMAND cceda_gmsh_job_workspace_tests)

    add_executable(cceda_geometry_map_tests
        tests/GeometryMapTests.cpp)
    target_link_libraries(cceda_geometry_map_tests PRIVATE
        cceda_meshing_protocol)
    add_test(
        NAME meshing.geometry_map
        COMMAND cceda_geometry_map_tests)

    add_executable(cceda_worker_mesh_artifact_validator_tests
        tests/WorkerMeshArtifactValidatorTests.cpp)
    target_link_libraries(cceda_worker_mesh_artifact_validator_tests PRIVATE
        cceda_application
        cceda_mesh_codec)
    add_test(
        NAME application.worker_mesh_artifact_validator
        COMMAND cceda_worker_mesh_artifact_validator_tests)

    add_executable(cceda_meshing_job_controller_tests
        tests/MeshingJobControllerTests.cpp)
    target_link_libraries(cceda_meshing_job_controller_tests PRIVATE
        Qt6::Core
        cceda_application
        cceda_mesh_quality_json
        cceda_geometry_occ
        TKTopAlgo
        TKBRep
        TKPrim)
    set_property(TARGET cceda_meshing_job_controller_tests
        PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_dependencies(cceda_meshing_job_controller_tests cceda_gmsh_worker cceda_native_worker)
    add_test(
        NAME application.meshing_job_controller
        COMMAND cceda_meshing_job_controller_tests
                $<TARGET_FILE:cceda_gmsh_worker>
                ${CCEDA_GMSH_EXECUTABLE}
                "${CCEDA_TEST_STEP_FILE}"
                $<TARGET_FILE:cceda_native_worker>)
    set_tests_properties(application.meshing_job_controller PROPERTIES
        TIMEOUT 90
        LABELS "integration;application;meshing"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_project_package_tests tests/ProjectPackageTests.cpp)
    target_link_libraries(cceda_project_package_tests PRIVATE cceda_project_package
        cceda_project_zip cceda_geometry_occ TKDESTEP TKXCAF TKPrim TKBRep)
    add_test(NAME persistence.project_package COMMAND cceda_project_package_tests
        "${CCEDA_TEST_STEP_FILE}")
    set_tests_properties(persistence.project_package PROPERTIES TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_geometry_import_tests tests/GeometryImportTests.cpp)
    target_link_libraries(cceda_geometry_import_tests PRIVATE
        cceda_geometry_occ
        TKDESTEP
        TKXCAF
        TKLCAF
        TKCAF
        TKPrim
        TKTopAlgo
        TKBRep
        TKG3d)
    set_property(TARGET cceda_geometry_import_tests PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(
        NAME geometry.import_step
        COMMAND cceda_geometry_import_tests
                "${CCEDA_TEST_STEP_FILE}")
    set_tests_properties(geometry.import_step PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_geometry_snapshot_tests
        tests/GeometrySnapshotTests.cpp)
    target_link_libraries(cceda_geometry_snapshot_tests PRIVATE
        Qt6::Core
        cceda_geometry_occ
        TKTopAlgo
        TKBRep
        TKPrim)
    set_property(TARGET cceda_geometry_snapshot_tests PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(
        NAME geometry.meshing_snapshot
        COMMAND cceda_geometry_snapshot_tests
                "${CCEDA_TEST_STEP_FILE}")
    set_tests_properties(geometry.meshing_snapshot PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_geometry_validation_tests tests/GeometryValidationTests.cpp)
    target_link_libraries(cceda_geometry_validation_tests PRIVATE
        cceda_geometry_occ TKPrim TKTopAlgo TKBRep)
    set_property(TARGET cceda_geometry_validation_tests PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(NAME geometry.solid_validation COMMAND cceda_geometry_validation_tests)
    set_tests_properties(geometry.solid_validation PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_geometry_query_tests tests/GeometryQueryTests.cpp)
    target_link_libraries(cceda_geometry_query_tests PRIVATE
        cceda_geometry_occ TKPrim TKTopAlgo TKBRep)
    set_property(TARGET cceda_geometry_query_tests PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(NAME geometry.query_properties COMMAND cceda_geometry_query_tests)
    set_tests_properties(geometry.query_properties PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")

    add_executable(cceda_geometry_healing_tests tests/GeometryHealingTests.cpp)
    target_link_libraries(cceda_geometry_healing_tests PRIVATE
        cceda_geometry_occ TKDESTEP TKXCAF TKLCAF TKCAF TKPrim TKTopAlgo TKBRep)
    set_property(TARGET cceda_geometry_healing_tests PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    add_test(NAME geometry.healing COMMAND cceda_geometry_healing_tests)
    set_tests_properties(geometry.healing PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CCEDA_QT_ROOT}/bin;PATH=path_list_prepend:${OpenCASCADE_BINARY_DIR}")
    set_target_properties(
        cceda_geometry_tree_model_tests
        cceda_domain_tests
        cceda_mesh_model_tests
        cceda_mesh_quality_tests
        cceda_native_tetrahedral_optimizer_tests
        cceda_mesh_binary_codec_tests
        cceda_mesh_quality_json_tests
        cceda_viewport_widget_tests
        cceda_gmsh_msh41_reader_tests
        cceda_gmsh_msh41_mesh_exporter_tests
        cceda_composite_mesh_exporter_tests
        cceda_vtk_vtu_mesh_exporter_tests
        cceda_abaqus_inp_mesh_exporter_tests
        cceda_mesh_export_job_controller_tests
        cceda_mesh_export_transaction_tests
        cceda_geometry_map_tests
        cceda_geometry_import_tests
        cceda_geometry_snapshot_tests
        cceda_geometry_validation_tests
        cceda_geometry_query_tests
        cceda_geometry_healing_tests
        PROPERTIES
        FOLDER "Tests")
endif()
