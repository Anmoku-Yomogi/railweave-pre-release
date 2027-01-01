#pragma once

#include "core/Data.h"
#include "import/NimbySaveTimetableImporter.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace topodia::import {

/// 写回预演诊断级别。
enum class WriteBackDiagnosticSeverity {
    Info,
    Warning,
    Error
};

/// 写回预演与护栏校验诊断项。
struct WriteBackDiagnostic {
    WriteBackDiagnosticSeverity severity = WriteBackDiagnosticSeverity::Info;
    std::string code;
    std::string message;
    core::TrainID trainId;
    std::string scheduleId;
};

/// 单趟派生车次与模板在某一中间停站的停站时长差异。
struct NimbySubLineStopDiff {
    std::string stationName;
    int64_t templateDwellSec = 0;
    int64_t trainDwellSec = 0;
    int64_t deltaSec = 0;
};

/// 单趟派生车次独立修改停站时生成的 NIMBY Rails 副线路创建引导清单。
struct NimbySubLineGuidance {
    core::TrainID trainId;
    std::string trainNumber;
    std::string scheduleId;
    std::string lineName;
    std::vector<NimbySubLineStopDiff> stopDiffs;
    std::string formattedChecklistText;
};

/// 作用域 A：单条 NIMBY `0x6` LineTiming 停站时长写回补丁项。
struct NimbyStopTimePatchItem {
    std::string scheduleId;
    std::string lineName;
    core::TrainID templateTrainId;
    int affectedDispatchCount = 0;
    bool selected = true;
    std::string summary;
    /// 若设置且 perStopSeconds 为空，则全线统一改写 default_stop_time 及所有站点为继承该默认值；
    /// 若同时设置 perStopSeconds，则同步更新 default_stop_time 与未覆盖的继承站。
    std::optional<int64_t> uniformDefaultSeconds;
    /// 按 rawStopIndex 映射的逐站目标停站秒数；std::nullopt 表示恢复继承线路默认值。
    std::map<int, std::optional<int64_t>> perStopSeconds;
};

/// 作用域 B：单条 NIMBY `OperatingGroup` 排班规则写回补丁项。
struct NimbyOperatingPatchItem {
    std::string operatingGroupId;
    std::string groupLabel;
    int entryIndex = -1;
    int stackedIndex = -1;
    bool selected = true;
    std::string summary;
    std::optional<int64_t> newTimeSeconds;
    std::optional<int> newRepeatCount;
    std::optional<bool> newRepeatIsMax;
    int distributionGroupIndex = -1;
    std::optional<int> newDistributionMode;
    std::optional<int64_t> newFixedIntervalSeconds;
    std::optional<int64_t> newManualDurationSeconds;
};

/// 结构化写回预演计划（供 M5 导出向导交互展示、勾选与护栏校验）。
struct NimbyWriteBackPlan {
    std::string sourceSavePath;
    std::string sourceFingerprint;
    std::string saveRelease;
    bool versionSupported = false;
    std::vector<NimbyStopTimePatchItem> stopTimePatches;
    std::vector<NimbyOperatingPatchItem> operatingPatches;
    std::vector<WriteBackDiagnostic> diagnostics;
    std::vector<NimbySubLineGuidance> subLineGuidances;

    bool hasBlockingErrors() const;
    bool hasSelectedChanges() const;
    std::string formatFullSubLineGuidanceText() const;
};

/// 五步原子写出与内存双复核结果。
struct NimbyWriteBackResult {
    /// success 表示副本已经写入。可选清单失败时仅设置 summaryWarning。
    bool success = false;
    std::string errorCode;
    std::string errorMessage;
    std::string targetSavePath;
    std::string summaryFilePath;
    int appliedStopPatchCount = 0;
    int appliedOperatingPatchCount = 0;
    std::size_t verifiedStationCount = 0;
    std::size_t verifiedLineCount = 0;
    std::size_t verifiedOperatingGroupCount = 0;
    int collateralDriftCount = 0;
    std::string verificationReport;
    std::string summaryWarning;
};

/// 二进制检测得到的单个停站时间字段快照（用于测试与自检）。
struct NimbyInspectedStopField {
    std::size_t off = 0;
    std::size_t length = 0;
    uint64_t half = 0;
    double seconds = 0.0;
    float legDistance = 0.0f;
    float legSpeed = 0.0f;
    std::size_t modeOff = 0;
    bool isManual = false;
    bool isDefault = false;
};

/// 二进制检测得到的单条 `0x6` 路线停站时长输入快照。
struct NimbyInspectedLineTiming {
    std::string scheduleId;
    std::string name;
    std::vector<NimbyInspectedStopField> stops;
    std::optional<NimbyInspectedStopField> defaultStop;
};

/// 纯 C++17 NIMBY Rails 1.19.10 二进制受限写回引擎（零 Qt 依赖）。
class NimbySaveTimetableWriter {
public:
    /// 基于当前工程文档与源存档构建写回预演计划并执行全部写前护栏校验。
    static NimbyWriteBackPlan buildWriteBackPlan(
        const core::ProjectDocument& doc,
        const std::string& sourceSavePath);

    /// 按勾选的计划反向解压全量复读、校验零漂移，再分别原子写入副本和可选清单。
    static NimbyWriteBackResult writeTimetableToNewSave(
        const NimbyWriteBackPlan& plan,
        const std::string& targetSavePath,
        bool writeSummaryTxt = true);

    /// 从 `.nimbyrails5` 存档检测并读取全部 `0x6` 路线的停站时长输入字段（含无参考列车 `0x00` 线路）。
    static core::OperationResult<std::vector<NimbyInspectedLineTiming>> inspectLineTimingsFromSave(
        const std::string& savePath);

    /// 从 `.nimbyrails5` 存档检测并读取全部 `OperatingGroup` 排班规则（语言无关扫描）。
    static core::OperationResult<std::vector<NimbyRawOperatingGroup>> inspectOperatingGroupsFromSave(
        const std::string& savePath);
};

}  // namespace topodia::import
