#pragma once

#include "Data.h"

#include <vector>

namespace topodia::validation {

/// 分级校验服务：按 Basic / Structural / Global / BusinessWarning 四级返回结构化结果。
class ProjectValidator {
public:
    /// 基础校验：字段范围、ID 非空、时间非负、TrainType 两层继承约束等。
    static std::vector<core::ValidationResult> validateBasic(const core::ProjectDocument& doc);

    /// 结构校验：拓扑引用存在性、Line 连续性、SectionNet 单复线物理方向组合、Schedule 与 Route 语义对齐。
    static std::vector<core::ValidationResult> validateStructural(const core::ProjectDocument& doc);

    /// 全局校验：跨模块外键（Layout/DiagramConfig）、DefaultNet 存在性、孤立车站提示等。
    static std::vector<core::ValidationResult> validateGlobal(const core::ProjectDocument& doc);

    /// 业务警告：同区间单线相向/同向追踪间隔冲突、时刻倒流或异常停站等。
    static std::vector<core::ValidationResult> validateBusinessWarnings(const core::ProjectDocument& doc);

    /// Reuse the per-train parts of the project rules, without scanning other trains.
    static std::vector<core::ValidationResult> validateTrain(const core::ProjectDocument& doc,
                                                              const core::Train& train);
    static bool isBlockingError(const core::ValidationResult& issue);

    /// 执行全量分级校验。
    static std::vector<core::ValidationResult> validateAll(const core::ProjectDocument& doc,
                                                           bool includeBusinessWarnings = true);

    /// 判断结果集中是否存在阻断性错误（Basic、Structural 或 Global 外键引用错误）。
    static bool hasBlockingErrors(const std::vector<core::ValidationResult>& results);
};

}  // namespace topodia::validation
