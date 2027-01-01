#pragma once

#include "import/NimbySaveStationImporter.h"
#include "support/import/NimbyWriteBackFiles.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace topodia::test_support::writeback_files {

namespace fs = std::filesystem;
using import::NimbySaveTimetableWriter;
using import::NimbyWriteBackPlan;
using persistence::detail::FileStep;

inline std::string readBytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    assert(input.is_open());
    std::string bytes(static_cast<std::size_t>(fs::file_size(path)), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    assert(input.good());
    return bytes;
}

inline void checkPublication(const NimbyWriteBackPlan& plan, const std::string& sourceBytes,
                             const std::string& zstdHint) {
    // 只对临时源副本建立链接，原始真档仅提供字节基准。
    const auto source = fs::u8path(plan.sourceSavePath);
    const auto dir = source.parent_path() / "atomic";
    const auto target = dir / fs::u8path("写回副本.nimbyrails5");
    const auto summary = dir / fs::u8path("写回副本.writeback_summary.txt");
    const auto legacy = fs::u8path(target.u8string() + ".partial");
    const auto path = target.u8string();
    const auto first = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, path);
    assert(first.success && first.summaryFilePath == summary.u8string() && first.summaryWarning.empty());
    const auto previous = readBytes(target);
    const auto previousSummary = readBytes(summary);
    assert(previous != sourceBytes && previous.find('\0') < previous.size() - 1);
    assert(!previousSummary.empty());
    const auto parsed = import::NimbySaveStationImporter::parseSaveFile(path, zstdHint);
    assert(parsed.success && parsed.value.verifiedRegistry);

    // 上次进程遗留的固定临时名必须保持原样。
    const std::string sentinel("stale\0partial", 13);
    std::ofstream output(legacy, std::ios::binary);
    output << sentinel;
    output.close();
    assert(output.good());
    const auto expectFiles = [&](const std::string& copyBytes, const std::string& summaryBytes) {
        const auto actualSource = readBytes(source);
        const auto actualCopy = readBytes(target);
        const auto actualSummary = readBytes(summary);
        const auto actualLegacy = readBytes(legacy);
        assert(actualSource == sourceBytes && actualCopy == copyBytes);
        assert(actualSummary == summaryBytes && actualLegacy == sentinel);
        const auto count = std::distance(fs::directory_iterator(dir), fs::directory_iterator{});
        assert(count == 3); // 禁止额外备份、残留临时文件。
    };
    expectFiles(previous, previousSummary);

    auto next = plan;
    assert(next.stopTimePatches.size() == 1 && next.stopTimePatches.front().selected);
    next.stopTimePatches.front().perStopSeconds.at(1) = 110;
    next.stopTimePatches.front().summary = "second generation: 110s";
    for (const auto failureStep : {FileStep::Write, FileStep::Flush, FileStep::Close}) {
        bool reachedFailure = false;
        bool triedSummary = false;
        const auto writeFailed = import::writeback::writeWithFileCheck(next, path, true,
            [&](FileStep step, const fs::path& destination) {
                if (destination == summary) triedSummary = true;
                if (destination != target || step != failureStep) return true;
                reachedFailure = true;
                return false;
            });
        assert(reachedFailure && !triedSummary && !writeFailed.success);
        assert(writeFailed.errorCode == "WRITE_PARTIAL_IO_ERROR" && writeFailed.summaryFilePath.empty());
        expectFiles(previous, previousSummary);
    }
    std::cout << "  [PASS] NIMBY copy write, flush and close failures preserved all files.\n";

    bool blockedCopy = false;
    bool attemptedSummary = false;
    const auto failed = import::writeback::writeWithFileCheck(next, path, true,
        [&](FileStep step, const fs::path& destination) {
            if (destination == summary) attemptedSummary = true;
            if (step != FileStep::Replace || destination != target) return true;
            blockedCopy = true;
            return false;
        });
    assert(blockedCopy && !attemptedSummary && !failed.success && failed.summaryFilePath.empty());
    assert(failed.errorCode == "ATOMIC_RENAME_FAILED");
    expectFiles(previous, previousSummary);
    std::cout << "  [PASS] NIMBY first binary copy, replacement failure and stale .partial.\n";

#ifdef _WIN32
    const HANDLE handle = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(handle != INVALID_HANDLE_VALUE);
    const auto locked = NimbySaveTimetableWriter::writeTimetableToNewSave(next, path);
    const BOOL released = CloseHandle(handle);
    assert(released && !locked.success && locked.errorCode == "ATOMIC_RENAME_FAILED");
    expectFiles(previous, previousSummary);
    std::cout << "  [PASS] NIMBY Windows open target denied replacement.\n";
#endif

    bool blockedSummary = false;
    const auto partial = import::writeback::writeWithFileCheck(next, path, true,
        [&](FileStep step, const fs::path& destination) {
            if (step != FileStep::Replace || destination != summary) return true;
            blockedSummary = true;
            return false;
        });
    assert(blockedSummary && partial.success && partial.summaryFilePath.empty());
    assert(!partial.summaryWarning.empty() && partial.collateralDriftCount == 0);
    const auto updated = readBytes(target);
    assert(updated != previous);
    expectFiles(updated, previousSummary);
    const auto reparsed = import::NimbySaveStationImporter::parseSaveFile(path, zstdHint);
    assert(reparsed.success && reparsed.value.verifiedRegistry);

    const auto retry = NimbySaveTimetableWriter::writeTimetableToNewSave(next, path);
    assert(retry.success && retry.summaryWarning.empty() && retry.summaryFilePath == summary.u8string());
    const auto updatedSummary = readBytes(summary);
    assert(updatedSummary != previousSummary && updatedSummary.find("110s") != std::string::npos);
    expectFiles(updated, updatedSummary);
    const auto noSummary = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, path, false);
    assert(noSummary.success && noSummary.summaryFilePath.empty() && noSummary.summaryWarning.empty());
    expectFiles(previous, updatedSummary);
    std::cout << "  [PASS] NIMBY summary replacement failure, verified copy, retry and opt-out.\n";

    const auto sourceAlias = dir / "source_alias.nimbyrails5";
    fs::create_hard_link(source, sourceAlias);
    const auto rejected = NimbySaveTimetableWriter::writeTimetableToNewSave(next, sourceAlias.u8string());
    assert(!rejected.success && rejected.errorCode == "CANNOT_OVERWRITE_SOURCE_SAVE");
    const auto aliasBytes = readBytes(sourceAlias);
    assert(aliasBytes == sourceBytes);
    fs::remove(sourceAlias);
    expectFiles(previous, updatedSummary);
    for (const auto& conflict : {source, target}) {
        fs::remove(summary);
        fs::create_hard_link(conflict, summary);
        const auto oldBytes = readBytes(conflict);
        const auto result = NimbySaveTimetableWriter::writeTimetableToNewSave(
            conflict == source ? next : plan, path);
        assert(result.success && result.summaryFilePath.empty() && !result.summaryWarning.empty());
        expectFiles(conflict == source ? updated : previous, oldBytes);
    }
    std::cout << "  [PASS] NIMBY source, target and summary hard-link conflicts.\n";
}

}  // namespace topodia::test_support::writeback_files
