#pragma once

#include "core/AtomicFileWriter.h"
#include "support/import/NimbySaveTimetableWriter.h"

namespace topodia::import::writeback {

// 仅本次写回携带检查点。测试可在真正发布副本或清单前模拟失败。
NimbyWriteBackResult writeWithFileCheck(const NimbyWriteBackPlan& plan,
                                        const std::string& targetSavePath,
                                        bool writeSummaryTxt,
                                        const persistence::detail::FileCheck& check);

inline core::OperationResult<void> publishCopy(const std::string& path,
                                                const std::vector<uint8_t>& bytes,
                                                const persistence::detail::FileCheck& check) {
    using core::OperationResult;
    const std::string_view content(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto saved = persistence::detail::writeAtomicFile(path, content, false, check);
    if (saved.success) return saved;

    if (saved.errorCode == "IO_CREATE_DIR_FAILED")
        return OperationResult<void>::fail("CREATE_DIR_FAILED", "无法创建目标存档目录：" + path);
    if (saved.errorCode == "IO_OPEN_FAILED")
        return OperationResult<void>::fail("WRITE_PARTIAL_FAILED",
            "无法检查目标存档或创建临时文件，请检查路径和权限：" + path);
    if (saved.errorCode == "IO_WRITE_FAILED")
        return OperationResult<void>::fail("WRITE_PARTIAL_IO_ERROR",
            "写入或校验临时文件失败，请检查磁盘空间：" + path);
    if (saved.errorCode == "IO_RENAME_FAILED")
        return OperationResult<void>::fail("ATOMIC_RENAME_FAILED",
            "无法替换目标存档，请检查文件是否被占用或改动：" + path);
    return saved;
}

}  // namespace topodia::import::writeback
