cmake_minimum_required(VERSION 3.16)
project(NetDia VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(railweave_apply_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall -Wextra -Wpedantic
            -finput-charset=UTF-8 -fexec-charset=UTF-8)
    endif()
endfunction()

# 1. Core Data / Validation / Persistence（纯 C++17，零 Qt 依赖）
add_library(railweave_core STATIC
    src/core/Data.cpp
    src/core/Data.h
    src/core/Json.cpp
    src/core/Json.h
    src/core/Validation.cpp
    src/core/Validation.h
    src/core/Persistence.cpp
    src/core/Persistence.h
)

target_include_directories(railweave_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
)
railweave_apply_warnings(railweave_core)

# 1b. Logic Layer（纯 C++17：PathFinder 寻路、RouteService、时间解析、TimetableService、DiagramService、OCR匹配与高阶辅助排图，零 Qt 依赖）
add_library(railweave_logic STATIC
    src/logic/AssistScheduler.cpp
    src/logic/AssistScheduler.h
    src/logic/ConflictChecker.cpp
    src/logic/ConflictChecker.h
    src/logic/DiagramService.cpp
    src/logic/DiagramService.h
    src/logic/MeetingAnalyzer.cpp
    src/logic/MeetingAnalyzer.h
    src/logic/NimbyLineParser.cpp
    src/logic/NimbyLineParser.h
    src/logic/NimbyRouteMatcher.cpp
    src/logic/NimbyRouteMatcher.h
    src/logic/PathFinder.cpp
    src/logic/PathFinder.h
    src/logic/RouteService.cpp
    src/logic/RouteService.h
    src/logic/RunTimeCalibrator.cpp
    src/logic/RunTimeCalibrator.h
    src/logic/StationMatcher.cpp
    src/logic/StationMatcher.h
    src/logic/TimeUtils.cpp
    src/logic/TimeUtils.h
    src/logic/TimetableService.cpp
    src/logic/TimetableService.h
)

target_link_libraries(railweave_logic PUBLIC railweave_core)
railweave_apply_warnings(railweave_logic)

# 2. Application Layer（纯 C++17：命令系统、布局排版工具、会话管理，零 Qt 依赖）
add_library(railweave_app STATIC
    src/app/Commands.cpp
    src/app/Commands.h
    src/app/LayoutFormatter.cpp
    src/app/LayoutFormatter.h
    src/app/ProjectSession.cpp
    src/app/ProjectSession.h
    src/app/TrainCommands.cpp
    src/app/TrainCommands.h
)

target_link_libraries(railweave_app PUBLIC railweave_core railweave_logic)
railweave_apply_warnings(railweave_app)

# 2b. Import 模块（纯 C++17：.oud2 解析/拼接导入，零 Qt 依赖）
add_library(railweave_import STATIC
    src/import/CrossFileTrainLinker.cpp
    src/import/CrossFileTrainLinker.h
    src/import/MultiOud2Stitcher.cpp
    src/import/MultiOud2Stitcher.h
    src/import/NimbySaveStationImporter.cpp
    src/import/NimbySaveStationImporter.h
    src/import/Oud2Parser.cpp
    src/import/Oud2Parser.h
    src/import/Oud2TopologyBuilder.cpp
    src/import/Oud2TopologyBuilder.h
    src/import/Oud2TrainExtractor.cpp
    src/import/Oud2TrainExtractor.h
    src/import/Oud2Types.h
)

target_link_libraries(railweave_import PUBLIC railweave_app)
if(UNIX)
    target_link_libraries(railweave_import PUBLIC ${CMAKE_DL_LIBS})
endif()
railweave_apply_warnings(railweave_import)

# 3. Qt 6 GUI 可执行程序
find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_library(railweave_gui STATIC
    src/gui/AppSettings.cpp
    src/gui/AppSettings.h
    src/gui/AssistDialogs.cpp
    src/gui/AssistDialogs.h
    src/gui/DiagramCanvasWidget.cpp
    src/gui/DiagramCanvasWidget.h
    src/gui/Dialogs.cpp
    src/gui/Dialogs.h
    src/gui/GraphicsItems.cpp
    src/gui/GraphicsItems.h
    src/gui/IconFactory.cpp
    src/gui/IconFactory.h
    src/gui/MainWindow.cpp
    src/gui/MainWindow.h
    src/gui/MinimapWidget.cpp
    src/gui/MinimapWidget.h
    src/gui/NetworkScene.cpp
    src/gui/NetworkScene.h
    src/gui/NetworkView.cpp
    src/gui/NetworkView.h
    src/gui/NimbyOcrClient.cpp
    src/gui/NimbyOcrClient.h
    src/gui/NimbyOcrDialog.cpp
    src/gui/NimbyOcrDialog.h
    src/gui/NimbySaveImportDialog.cpp
    src/gui/NimbySaveImportDialog.h
    src/gui/Oud2ImportDialogs.cpp
    src/gui/Oud2ImportDialogs.h
    src/gui/Panels.cpp
    src/gui/Panels.h
    src/gui/QtSessionBridge.cpp
    src/gui/QtSessionBridge.h
    src/gui/RouteOverlay.cpp
    src/gui/RouteOverlay.h
    src/gui/RoutePanel.cpp
    src/gui/RoutePanel.h
    src/gui/SchedulingWorkbench.cpp
    src/gui/SchedulingWorkbench.h
    src/gui/SignalBoxEditorDialog.cpp
    src/gui/SignalBoxEditorDialog.h
    src/gui/StationSearchUtils.cpp
    src/gui/StationSearchUtils.h
    src/gui/TimetableEditorDialog.cpp
    src/gui/TimetableEditorDialog.h
    src/gui/TrainPanels.cpp
    src/gui/TrainPanels.h
    src/gui/TrainPickerWidget.cpp
    src/gui/TrainPickerWidget.h
)

set_target_properties(railweave_gui PROPERTIES AUTOMOC ON)
target_link_libraries(railweave_gui PUBLIC railweave_app railweave_import Qt6::Widgets)
railweave_apply_warnings(railweave_gui)

set(NETDIA_EXE_SOURCES
    src/main.cpp
)
if(WIN32)
    list(APPEND NETDIA_EXE_SOURCES src/netdia.rc)
endif()

add_executable(NetDia WIN32
    ${NETDIA_EXE_SOURCES}
)
target_link_libraries(NetDia PRIVATE railweave_gui)
railweave_apply_warnings(NetDia)

# 4. 单元测试与 GUI 冒烟测试
enable_testing()

add_executable(phase1_tests tests/Phase1Tests.cpp)
target_link_libraries(phase1_tests PRIVATE railweave_core)
railweave_apply_warnings(phase1_tests)
add_test(NAME Phase1Tests COMMAND phase1_tests)

add_executable(phase2_app_tests tests/Phase2AppTests.cpp)
target_link_libraries(phase2_app_tests PRIVATE railweave_app)
railweave_apply_warnings(phase2_app_tests)
add_test(NAME Phase2AppTests COMMAND phase2_app_tests)

add_executable(phase2_gui_smoke_test tests/Phase2GuiSmokeTest.cpp)
target_link_libraries(phase2_gui_smoke_test PRIVATE railweave_gui)
target_compile_definitions(phase2_gui_smoke_test PRIVATE
    RAILWEAVE_KYUSHU_SAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/samples/kyushu_station_lines.rwproj"
)
railweave_apply_warnings(phase2_gui_smoke_test)
add_test(NAME Phase2GuiSmokeTest COMMAND phase2_gui_smoke_test)
set_tests_properties(Phase2GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(phase3_logic_tests tests/Phase3LogicTests.cpp)
target_link_libraries(phase3_logic_tests PRIVATE railweave_logic)
railweave_apply_warnings(phase3_logic_tests)
add_test(NAME Phase3LogicTests COMMAND phase3_logic_tests)

add_executable(phase4_logic_tests tests/Phase4LogicTests.cpp)
target_link_libraries(phase4_logic_tests PRIVATE railweave_logic)
railweave_apply_warnings(phase4_logic_tests)
add_test(NAME Phase4LogicTests COMMAND phase4_logic_tests)

add_executable(phase34_app_tests tests/Phase34AppTests.cpp)
target_link_libraries(phase34_app_tests PRIVATE railweave_app)
railweave_apply_warnings(phase34_app_tests)
add_test(NAME Phase34AppTests COMMAND phase34_app_tests)

add_executable(phase34_gui_smoke_test tests/Phase34GuiSmokeTest.cpp)
target_link_libraries(phase34_gui_smoke_test PRIVATE railweave_gui)
railweave_apply_warnings(phase34_gui_smoke_test)
add_test(NAME Phase34GuiSmokeTest COMMAND phase34_gui_smoke_test)
set_tests_properties(Phase34GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(diagram_service_tests tests/DiagramServiceTests.cpp)
target_link_libraries(diagram_service_tests PRIVATE railweave_logic)
railweave_apply_warnings(diagram_service_tests)
add_test(NAME DiagramServiceTests COMMAND diagram_service_tests)

add_executable(phase5_workbench_smoke_test tests/Phase5WorkbenchSmokeTest.cpp)
target_link_libraries(phase5_workbench_smoke_test PRIVATE railweave_gui)
railweave_apply_warnings(phase5_workbench_smoke_test)
add_test(NAME Phase5WorkbenchSmokeTest COMMAND phase5_workbench_smoke_test)
set_tests_properties(Phase5WorkbenchSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(nimby_ocr_logic_tests tests/NimbyOcrLogicTests.cpp)
target_link_libraries(nimby_ocr_logic_tests PRIVATE railweave_logic)
railweave_apply_warnings(nimby_ocr_logic_tests)
add_test(NAME NimbyOcrLogicTests COMMAND nimby_ocr_logic_tests)

add_executable(stage6_assist_logic_tests tests/Stage6AssistLogicTests.cpp)
target_link_libraries(stage6_assist_logic_tests PRIVATE railweave_logic)
railweave_apply_warnings(stage6_assist_logic_tests)
add_test(NAME Stage6AssistLogicTests COMMAND stage6_assist_logic_tests)

add_executable(oud2_import_tests tests/Oud2ImportTests.cpp)
target_link_libraries(oud2_import_tests PRIVATE railweave_import)
target_compile_definitions(oud2_import_tests PRIVATE
    RAILWEAVE_OUD2_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples/oudFile"
)
railweave_apply_warnings(oud2_import_tests)
add_test(NAME Oud2ImportTests COMMAND oud2_import_tests)

add_executable(stage56_gui_smoke_test tests/Stage56GuiSmokeTest.cpp)
target_link_libraries(stage56_gui_smoke_test PRIVATE railweave_gui)
target_compile_definitions(stage56_gui_smoke_test PRIVATE
    RAILWEAVE_OUD2_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples/oudFile"
)
railweave_apply_warnings(stage56_gui_smoke_test)
add_test(NAME Stage56GuiSmokeTest COMMAND stage56_gui_smoke_test)
set_tests_properties(Stage56GuiSmokeTest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(nimby_save_import_tests tests/NimbySaveImportTests.cpp)
target_link_libraries(nimby_save_import_tests PRIVATE railweave_import)
target_compile_definitions(nimby_save_import_tests PRIVATE
    RAILWEAVE_NIMBY_TEST_SAVE="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/testSave/九州聯合客運鉄道.nimbyrails5"
    RAILWEAVE_NIMBY_ZSTD_HINT="${CMAKE_CURRENT_SOURCE_DIR}/src/import/nimbySavesParser/src/libzstd.dll"
)
railweave_apply_warnings(nimby_save_import_tests)
add_test(NAME NimbySaveImportTests COMMAND nimby_save_import_tests)
