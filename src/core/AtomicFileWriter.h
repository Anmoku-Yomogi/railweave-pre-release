#pragma once

#include "Data.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace topodia::persistence::detail {

// 单次写入的内部检查点。测试可以在指定文件的某一步返回 false，不影响其他保存。
enum class FileStep { ReadBackup, Write, Flush, Close, Replace };
using FileCheck = std::function<bool(FileStep, const std::filesystem::path&)>;

// 同步写入整个字节区间，允许包含 NUL，调用者持有内容至函数返回。
core::OperationResult<void> writeAtomicFile(const std::string& targetPath,
                                            std::string_view content,
                                            bool createBackup,
                                            const FileCheck& check = {});

}  // namespace topodia::persistence::detail
