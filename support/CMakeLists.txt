# Support Edition 纯 C++17 高阶辅助逻辑库（零 Qt 依赖）
add_library(netdia_support_logic STATIC
    logic/AssistScheduler.cpp
    logic/AssistScheduler.h
    logic/MeetingAnalyzer.cpp
    logic/MeetingAnalyzer.h
)

target_include_directories(netdia_support_logic PUBLIC
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(netdia_support_logic PUBLIC railweave_logic)
railweave_apply_warnings(netdia_support_logic)

# Support Edition 纯 C++17 NIMBY 增量同步与写回库（零 Qt 依赖）
add_library(netdia_support_import STATIC
    import/NimbySaveSyncDiff.cpp
    import/NimbySaveSyncDiff.h
    import/NimbySaveTimetableWriter.cpp
    import/NimbySaveTimetableWriter.h
)

target_include_directories(netdia_support_import PUBLIC
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(netdia_support_import PUBLIC railweave_import netdia_support_logic)
railweave_apply_warnings(netdia_support_import)

# Support Edition Qt 6 GUI 扩展库
add_library(netdia_support_gui STATIC
    gui/AssistDialogUtils.h
    gui/AssistDialogs.h
    gui/AssistFixDialog.cpp
    gui/AssistFixDialog.h
    gui/BatchRenumberTrainsDialog.cpp
    gui/BatchRenumberTrainsDialog.h
    gui/MeetingTableDialog.cpp
    gui/MeetingTableDialog.h
    gui/NimbySaveExportDialog.cpp
    gui/NimbySaveExportDialog.h
    gui/NimbySaveSyncDialog.cpp
    gui/NimbySaveSyncDialog.h
    gui/NimbySaveWatcher.cpp
    gui/NimbySaveWatcher.h
    gui/SupportExtensionImpl.cpp
    gui/SupportExtensionImpl.h
    gui/StationPlatformAppearanceDialog.cpp
    gui/StationPlatformAppearanceDialog.h
)

set_target_properties(netdia_support_gui PROPERTIES AUTOMOC ON)
target_include_directories(netdia_support_gui PUBLIC
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(netdia_support_gui PUBLIC
    railweave_gui
    netdia_support_logic
    netdia_support_import
    Qt6::Widgets
)
railweave_apply_warnings(netdia_support_gui)

# Support Edition 自动注册启动对象库（OBJECT 库防止 MinGW 静态库裁剪无显式引用的静态注册器）
add_library(netdia_support_bootstrap OBJECT
    gui/SupportExtensionBootstrap.cpp
)
target_link_libraries(netdia_support_bootstrap PRIVATE netdia_support_gui)
railweave_apply_warnings(netdia_support_bootstrap)
