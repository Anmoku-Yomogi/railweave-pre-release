cmake_minimum_required(VERSION 3.16)
project(TopoDia VERSION 0.4.0 LANGUAGES CXX)

get_property(topodia_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT topodia_multi_config AND "${CMAKE_BUILD_TYPE}" STREQUAL "")
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type for single-config generators" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TOPODIA_ENABLE_SUPPORT "Build Support Edition extensions when support/ is present" ON)
if(TOPODIA_ENABLE_SUPPORT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/support/CMakeLists.txt")
    set(TOPODIA_SUPPORT_ACTIVE ON)
else()
    set(TOPODIA_SUPPORT_ACTIVE OFF)
endif()

function(topodia_apply_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall -Wextra -Wpedantic
            -finput-charset=UTF-8 -fexec-charset=UTF-8)
    endif()
endfunction()

# 1. Core Data / Validation / Persistence（纯 C++17，零 Qt 依赖）
add_library(topodia_core STATIC
    src/core/Data.cpp
    src/core/Data.h
    src/core/Json.cpp
    src/core/Json.h
    src/core/Validation.cpp
    src/core/Validation.h
    src/core/AtomicFileWriter.cpp
    src/core/AtomicFileWriter.h
    src/core/Persistence.cpp
    src/core/Persistence.h
)

target_include_directories(topodia_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
)
topodia_apply_warnings(topodia_core)

# 1b. Logic Layer（纯 C++17：PathFinder 寻路、RouteService、时间解析、TimetableService、DiagramService，零 Qt 依赖）
add_library(topodia_logic STATIC
    src/logic/StationYardTemplates.cpp
    src/logic/StationYardTemplates.h
    src/logic/StationTrackQuery.cpp
    src/logic/StationTrackQuery.h
    src/logic/ConflictChecker.cpp
    src/logic/ConflictChecker.h
    src/logic/DiagramService.cpp
    src/logic/DiagramService.h
    src/logic/PathFinder.cpp
    src/logic/PathFinder.h
    src/logic/RouteService.cpp
    src/logic/RouteService.h
    src/logic/RunTimeCalibrator.cpp
    src/logic/RunTimeCalibrator.h
    src/logic/TimeUtils.cpp
    src/logic/TimeUtils.h
    src/logic/TimetableService.cpp
    src/logic/TimetableService.h
)

target_link_libraries(topodia_logic PUBLIC topodia_core)
topodia_apply_warnings(topodia_logic)

# 2. Application Layer（纯 C++17：命令系统、布局排版工具、会话管理，零 Qt 依赖）
add_library(topodia_app STATIC
    src/app/AiBridgeService.cpp
    src/app/AiBridgeService.h
    src/app/Commands.cpp
    src/app/Commands.h
    src/app/LayoutFormatter.cpp
    src/app/LayoutFormatter.h
    src/app/ProjectSession.cpp
    src/app/ProjectSession.h
    src/app/TrainCommands.cpp
    src/app/TrainCommands.h
)

target_link_libraries(topodia_app PUBLIC topodia_core topodia_logic)
topodia_apply_warnings(topodia_app)

# 2b. Import 模块（纯 C++17：.nimbyrails5 存档路网与时刻表直读导入，零 Qt 依赖）
add_library(topodia_import STATIC
    src/import/NimbyBinaryUtils.cpp
    src/import/NimbyBinaryUtils.h
    src/import/NimbyImportCommon.cpp
    src/import/NimbyImportCommon.h
    src/import/NimbyTopoDiaTagRules.cpp
    src/import/NimbyTopoDiaTagRules.h
    src/import/NimbyRouteRemapper.cpp
    src/import/NimbyRouteRemapper.h
    src/import/NimbySaveRawParser.cpp
    src/import/NimbySaveRawParser.h
    src/import/NimbySaveStationImporter.cpp
    src/import/NimbySaveStationImporter.h
    src/import/NimbySaveTimetableImporter.cpp
    src/import/NimbySaveTimetableImporter.h
    src/import/NimbyStationLayoutPlanner.cpp
    src/import/NimbyStationLayoutPlanner.h
    src/import/NimbyTimetableBinaryParser.cpp
    src/import/NimbyTimetableBinaryParser.h
    src/import/NimbyTrackVoronoiBuilder.cpp
    src/import/NimbyTrackVoronoiBuilder.h
    src/import/NimbyZstdCodec.cpp
    src/import/NimbyZstdCodec.h
)

target_link_libraries(topodia_import PUBLIC topodia_app)
if(UNIX)
    target_link_libraries(topodia_import PUBLIC ${CMAKE_DL_LIBS})
endif()
topodia_apply_warnings(topodia_import)

# 3. Qt 6 纯 Free GUI 库（零 support/ 依赖，Free 与 Support 双模式共用）
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

add_library(topodia_gui STATIC
    src/gui/AiMcpServer.cpp
    src/gui/AiMcpServer.h
    src/gui/AiAssistantDialog.cpp
    src/gui/AiAssistantDialog.h
    src/gui/AiProposalReviewDialog.cpp
    src/gui/AiProposalReviewDialog.h
    src/gui/AppSettings.cpp
    src/gui/AppSettings.h
    src/gui/BatchGenerateTrainsDialog.cpp
    src/gui/BatchGenerateTrainsDialog.h
    src/gui/DiagramCanvasWidget.cpp
    src/gui/DiagramCanvasWidget.h
    src/gui/Dialogs.cpp
    src/gui/Dialogs.h
    src/gui/FloatingPropertyDrawer.cpp
    src/gui/FloatingPropertyDrawer.h
    src/gui/GlobalConflictPanel.cpp
    src/gui/GlobalConflictPanel.h
    src/gui/GraphicsItems.h
    src/gui/GuiUtils.cpp
    src/gui/GuiUtils.h
    src/gui/IconFactory.cpp
    src/gui/IconFactory.h
    src/gui/LineBadgeGraphicsItem.cpp
    src/gui/LineBadgeGraphicsItem.h
    src/gui/MainWindow.cpp
    src/gui/MainWindow.h
    src/gui/MainWindowFloatingBars.cpp
    src/gui/MainWindowMenus.cpp
    src/gui/MainWindowProjectIo.cpp
    src/gui/MinimapWidget.cpp
    src/gui/MinimapWidget.h
    src/gui/NetworkScene.cpp
    src/gui/NetworkScene.h
    src/gui/NetworkSceneContextMenu.cpp
    src/gui/NetworkSceneCurveTools.cpp
    src/gui/NetworkSceneLod.cpp
    src/gui/NetworkSceneSnap.cpp
    src/gui/NetworkSceneTools.cpp
    src/gui/NetworkView.cpp
    src/gui/NetworkView.h
    src/gui/NimbySaveImportDialog.cpp
    src/gui/NimbySaveImportDialog.h
    src/gui/NimbySaveImportDialogSteps.cpp
    src/gui/NimbySaveImportDialogTables.cpp
    src/gui/NimbyImportTask.h
    src/gui/NimbySaveImportDialogTasks.cpp
    src/gui/Panels.h
    src/gui/QtSessionBridge.cpp
    src/gui/QtSessionBridge.h
    src/gui/RenderFilterCache.cpp
    src/gui/RenderOptions.h
    src/gui/RouteOverlay.cpp
    src/gui/RouteOverlay.h
    src/gui/RoutePanel.cpp
    src/gui/RoutePanel.h
    src/gui/RunTimeCalibrationDialog.cpp
    src/gui/RunTimeCalibrationDialog.h
    src/gui/SchedulingWorkbench.cpp
    src/gui/SchedulingWorkbench.h
    src/gui/SchedulingWorkbenchAxisTable.cpp
    src/gui/LineTimetableModel.cpp
    src/gui/LineTimetableModel.h
    src/gui/TimetableIssues.h
    src/gui/LineTimetableWidget.cpp
    src/gui/LineTimetableWidget.h
    src/gui/SchedulingWorkbenchDialogs.cpp
    src/gui/SchedulingWorkbenchPlanPanel.cpp
    src/gui/SecondaryManagerDrawer.cpp
    src/gui/SecondaryManagerDrawer.h
    src/gui/SectionGraphicsItem.cpp
    src/gui/SectionGraphicsItem.h
    src/gui/SettingsDialog.cpp
    src/gui/SettingsDialog.h
    src/gui/SignalBoxCanvasWidget.cpp
    src/gui/SignalBoxCanvasWidget.h
    src/gui/SignalBoxEditorDialog.cpp
    src/gui/SignalBoxEditorDialog.h
    src/gui/StationTrackEditorDialog.cpp
    src/gui/StationTrackEditorDialog.h
    src/gui/StationTrackCanvasWidget.cpp
    src/gui/StationTrackCanvasWidget.h
    src/gui/StationGraphicsItem.cpp
    src/gui/StationGraphicsItem.h
    src/gui/StationSearchUtils.cpp
    src/gui/StationSearchUtils.h
    src/gui/StationTimetablePage.cpp
    src/gui/StationTimetablePage.h
    src/gui/SupportExtension.cpp
    src/gui/SupportExtension.h
    src/gui/TrackPickerDialog.cpp
    src/gui/TrackPickerDialog.h
    src/gui/TimetableEditorDialog.cpp
    src/gui/TimetableEditorDialog.h
    src/gui/TrainFilterIndex.cpp
    src/gui/TrainFilterIndex.h
    src/gui/TrainNumberRangeDialog.cpp
    src/gui/TrainNumberRangeDialog.h
    src/gui/TrainPanels.h
    src/gui/TrainPickerWidget.cpp
    src/gui/TrainPickerWidget.h
    src/gui/TrainTypesPage.cpp
    src/gui/TrainTypesPage.h
    src/gui/TrainsPage.cpp
    src/gui/TrainsPage.h
)

set_target_properties(topodia_gui PROPERTIES AUTOMOC ON)
if(NOT DEFINED TOPODIA_APP_VERSION OR TOPODIA_APP_VERSION STREQUAL "")
    set(_topodia_default_version "beta-1.1.0-pre12")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/version/version.md")
        file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version/version.md" _topodia_ver_lines LIMIT_COUNT 1 ENCODING UTF-8)
        if(_topodia_ver_lines)
            list(GET _topodia_ver_lines 0 _topodia_ver_first_line)
            if(_topodia_ver_first_line MATCHES "^##[ ]+([^ \r\n]+)")
                set(_topodia_default_version "${CMAKE_MATCH_1}")
            endif()
        endif()
    endif()
    set(TOPODIA_APP_VERSION "${_topodia_default_version}" CACHE STRING "TopoDia application version string" FORCE)
else()
    set(TOPODIA_APP_VERSION "${TOPODIA_APP_VERSION}" CACHE STRING "TopoDia application version string")
endif()
target_compile_definitions(topodia_gui PUBLIC TOPODIA_APP_VERSION="${TOPODIA_APP_VERSION}")
target_link_libraries(topodia_gui PUBLIC
    topodia_app
    topodia_import
    Qt6::Widgets
    Qt6::Network
)
topodia_apply_warnings(topodia_gui)

# 3b. Support Edition 扩展模块（按开关与目录存在性条件加载，单向依赖 topodia_*）
if(TOPODIA_SUPPORT_ACTIVE)
    message(STATUS "TopoDia build mode: Support Edition (TOPODIA_ENABLE_SUPPORT=ON)")
    add_subdirectory(support)
else()
    message(STATUS "TopoDia build mode: Free Edition (TOPODIA_ENABLE_SUPPORT=OFF)")
endif()

# 3c. TopoDia 可执行程序（Free 与 Support 双模式均完整构建）
set(TOPODIA_EXE_SOURCES
    src/main.cpp
)
set(TOPODIA_FREE_EXE_SOURCES
    src/main.cpp
)
if(WIN32)
    set_source_files_properties(src/topodia.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/topodia.ico")
    set_source_files_properties(src/topodia_free.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/topodia-free.ico")
    if(TOPODIA_SUPPORT_ACTIVE)
        list(APPEND TOPODIA_EXE_SOURCES src/topodia.rc)
        list(APPEND TOPODIA_FREE_EXE_SOURCES src/topodia_free.rc)
    else()
        list(APPEND TOPODIA_EXE_SOURCES src/topodia_free.rc)
    endif()
endif()

add_executable(TopoDia WIN32
    ${TOPODIA_EXE_SOURCES}
)
target_link_libraries(TopoDia PRIVATE topodia_gui)
if(TOPODIA_SUPPORT_ACTIVE)
    target_sources(TopoDia PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
    target_link_libraries(TopoDia PRIVATE topodia_support_gui)
    target_compile_definitions(TopoDia PRIVATE TOPODIA_SUPPORT_ENABLED=1)

    # 同步产出纯净 Free 版可执行程序，便于开发期同时启动对比测试 Free 与 Support 双版本
    add_executable(TopoDiaFree WIN32
        ${TOPODIA_FREE_EXE_SOURCES}
    )
    target_link_libraries(TopoDiaFree PRIVATE topodia_gui)
    topodia_apply_warnings(TopoDiaFree)
endif()
topodia_apply_warnings(TopoDia)

# 4. 单元测试与 GUI 冒烟测试
enable_testing()

# 测试和基准统一从这里创建，确保优化构建也执行标准 assert。
function(topodia_add_test_executable target_name)
    add_executable(${target_name} ${ARGN})
    topodia_apply_warnings(${target_name})
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${target_name} PRIVATE -UNDEBUG)
    endif()
endfunction()

# 4a. Free 核心单元测试（不依赖 support/）
topodia_add_test_executable(phase1_tests tests/Phase1Tests.cpp)
target_link_libraries(phase1_tests PRIVATE topodia_core)
add_test(NAME Phase1Tests COMMAND phase1_tests)

topodia_add_test_executable(phase2_app_tests tests/Phase2AppTests.cpp)
target_link_libraries(phase2_app_tests PRIVATE topodia_app)
add_test(NAME Phase2AppTests COMMAND phase2_app_tests)

topodia_add_test_executable(phase3_logic_tests tests/Phase3LogicTests.cpp)
target_link_libraries(phase3_logic_tests PRIVATE topodia_logic)
add_test(NAME Phase3LogicTests COMMAND phase3_logic_tests)

topodia_add_test_executable(phase4_logic_tests tests/Phase4LogicTests.cpp)
target_link_libraries(phase4_logic_tests PRIVATE topodia_logic)
add_test(NAME Phase4LogicTests COMMAND phase4_logic_tests)

topodia_add_test_executable(phase34_app_tests tests/Phase34AppTests.cpp)
target_link_libraries(phase34_app_tests PRIVATE topodia_app)
add_test(NAME Phase34AppTests COMMAND phase34_app_tests)

topodia_add_test_executable(diagram_service_tests tests/DiagramServiceTests.cpp)
target_link_libraries(diagram_service_tests PRIVATE topodia_logic)
add_test(NAME DiagramServiceTests COMMAND diagram_service_tests)

topodia_add_test_executable(nimby_save_import_tests tests/NimbySaveImportTests.cpp)
target_link_libraries(nimby_save_import_tests PRIVATE topodia_import)
if(TOPODIA_SUPPORT_ACTIVE)
    target_link_libraries(nimby_save_import_tests PRIVATE topodia_support_import)
    target_compile_definitions(nimby_save_import_tests PRIVATE TOPODIA_SUPPORT_ENABLED=1)
endif()
target_compile_definitions(nimby_save_import_tests PRIVATE
    TOPODIA_NIMBY_TEST_SAVE="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/testSave/九州聯合客運鉄道.nimbyrails5"
    TOPODIA_NIMBY_ZSTD_HINT="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/src/libzstd.dll"
)
add_test(NAME NimbySaveImportTests COMMAND nimby_save_import_tests)

# 4b. GUI 冒烟测试（Free 与 Support 双模式均运行；Support 下额外挂载 SupportExtension 并执行 Support 断言）
topodia_add_test_executable(phase2_gui_smoke_test tests/Phase2GuiSmokeTest.cpp)
target_link_libraries(phase2_gui_smoke_test PRIVATE topodia_gui)
if(TOPODIA_SUPPORT_ACTIVE)
    target_sources(phase2_gui_smoke_test PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
    target_link_libraries(phase2_gui_smoke_test PRIVATE topodia_support_gui)
    target_compile_definitions(phase2_gui_smoke_test PRIVATE TOPODIA_SUPPORT_ENABLED=1)
endif()
target_compile_definitions(phase2_gui_smoke_test PRIVATE
    TOPODIA_KYUSHU_SAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/samples/kyushu_station_lines.tdproj"
    TOPODIA_APP_ICON_PATH="${CMAKE_CURRENT_SOURCE_DIR}/assets/topodia.ico"
    TOPODIA_FREE_APP_ICON_PATH="${CMAKE_CURRENT_SOURCE_DIR}/assets/topodia-free.ico"
    TOPODIA_NIMBY_TEST_SAVE="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/testSave/九州聯合客運鉄道.nimbyrails5"
    TOPODIA_NIMBY_ZSTD_HINT="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/src/libzstd.dll"
)
add_test(NAME Phase2GuiSmokeTest COMMAND phase2_gui_smoke_test)
set_tests_properties(Phase2GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

topodia_add_test_executable(large_project_benchmark EXCLUDE_FROM_ALL tests/LargeProjectBenchmark.cpp)
target_link_libraries(large_project_benchmark PRIVATE topodia_gui)
if(WIN32)
    target_link_libraries(large_project_benchmark PRIVATE psapi)
endif()
if(TOPODIA_SUPPORT_ACTIVE)
    target_sources(large_project_benchmark PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
    target_link_libraries(large_project_benchmark PRIVATE topodia_support_gui)
    target_compile_definitions(large_project_benchmark PRIVATE TOPODIA_SUPPORT_ENABLED=1)
endif()

topodia_add_test_executable(phase34_gui_smoke_test tests/Phase34GuiSmokeTest.cpp)
target_link_libraries(phase34_gui_smoke_test PRIVATE topodia_gui)
if(TOPODIA_SUPPORT_ACTIVE)
    target_sources(phase34_gui_smoke_test PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
    target_link_libraries(phase34_gui_smoke_test PRIVATE topodia_support_gui)
    target_compile_definitions(phase34_gui_smoke_test PRIVATE TOPODIA_SUPPORT_ENABLED=1)
endif()
add_test(NAME Phase34GuiSmokeTest COMMAND phase34_gui_smoke_test)
set_tests_properties(Phase34GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

topodia_add_test_executable(phase5_workbench_smoke_test tests/Phase5WorkbenchSmokeTest.cpp)
target_link_libraries(phase5_workbench_smoke_test PRIVATE topodia_gui)
if(TOPODIA_SUPPORT_ACTIVE)
    target_sources(phase5_workbench_smoke_test PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
    target_link_libraries(phase5_workbench_smoke_test PRIVATE topodia_support_gui)
    target_compile_definitions(phase5_workbench_smoke_test PRIVATE TOPODIA_SUPPORT_ENABLED=1)
endif()
target_compile_definitions(phase5_workbench_smoke_test PRIVATE
    TOPODIA_NIMBY_TEST_SAVE="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/testSave/九州聯合客運鉄道.nimbyrails5"
    TOPODIA_NIMBY_ZSTD_HINT="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/src/libzstd.dll"
)
add_test(NAME Phase5WorkbenchSmokeTest COMMAND phase5_workbench_smoke_test)
set_tests_properties(Phase5WorkbenchSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# 4c. Support 专项测试
if(TOPODIA_SUPPORT_ACTIVE)
topodia_add_test_executable(stage6_assist_logic_tests tests/Stage6AssistLogicTests.cpp)
target_link_libraries(stage6_assist_logic_tests PRIVATE topodia_logic topodia_support_logic)
add_test(NAME Stage6AssistLogicTests COMMAND stage6_assist_logic_tests)

topodia_add_test_executable(stage56_gui_smoke_test tests/Stage56GuiSmokeTest.cpp)
target_sources(stage56_gui_smoke_test PRIVATE $<TARGET_OBJECTS:topodia_support_bootstrap>)
target_link_libraries(stage56_gui_smoke_test PRIVATE topodia_gui topodia_support_gui)
target_compile_definitions(stage56_gui_smoke_test PRIVATE TOPODIA_SUPPORT_ENABLED=1)
add_test(NAME Stage56GuiSmokeTest COMMAND stage56_gui_smoke_test)
set_tests_properties(Stage56GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

topodia_add_test_executable(nimby_save_writeback_tests tests/NimbySaveWriteBackTests.cpp)
target_link_libraries(nimby_save_writeback_tests PRIVATE topodia_import topodia_support_import topodia_support_logic)
target_compile_definitions(nimby_save_writeback_tests PRIVATE
    TOPODIA_NIMBY_TEST_SAVE="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/testSave/九州聯合客運鉄道.nimbyrails5"
    TOPODIA_NIMBY_ZSTD_HINT="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/src/libzstd.dll"
)
add_test(NAME NimbySaveWriteBackTests COMMAND nimby_save_writeback_tests)
set_tests_properties(NimbySaveWriteBackTests PROPERTIES SKIP_RETURN_CODE 77)
endif()
