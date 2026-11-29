#pragma once

#include "Data.h"
#include "Json.h"

#include <string>
#include <vector>

namespace railweave::persistence {

inline constexpr int kCurrentSchemaVersion = 1;
inline constexpr int kMinSupportedSchemaVersion = 1;

/// 工程反序列化加载结果，包含解析出的文档、版本迁移信息及校验问题列表。
struct LoadResult {
    core::ProjectDocument document;
    int originalSchemaVersion = 0;
    bool migrated = false;
    std::vector<core::ValidationResult> validationIssues;
};

/// 工程序列化与原子文件保存器。
class ProjectWriter {
public:
    static json::JsonValue toJson(const core::ProjectDocument& doc);

    static core::OperationResult<std::string> serializeToString(const core::ProjectDocument& doc,
                                                                int indent = 2);

    /// 原子保存工程文件：先写临时文件，可选备份原文件为 .bak，再原子替换目标文件。
    static core::OperationResult<void> saveToFile(const core::ProjectDocument& doc,
                                                  const std::string& filePath,
                                                  bool createBackup = true);

    static std::string recoveryFilePath(const std::string& projectFilePath);

    static core::OperationResult<void> saveRecoverySnapshot(const core::ProjectDocument& doc,
                                                            const std::string& projectFilePath);

    static bool hasRecoverySnapshot(const std::string& projectFilePath);

    static core::OperationResult<void> removeRecoverySnapshot(const std::string& projectFilePath);
};

/// 工程反序列化、版本管理与数据迁移解析器。
class ProjectParser {
public:
    static core::OperationResult<LoadResult> parseFromString(const std::string& jsonText,
                                                             bool runValidation = true);

    static core::OperationResult<LoadResult> loadFromFile(const std::string& filePath,
                                                          bool runValidation = true);

    /// 检查 schemaVersion 并在需要时执行向后兼容的逐级迁移。
    static core::OperationResult<int> migrateJsonIfNeeded(json::JsonValue& root);
};

}  // namespace railweave::persistence
