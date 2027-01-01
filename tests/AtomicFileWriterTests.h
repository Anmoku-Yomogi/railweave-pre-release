#pragma once

#include "core/AtomicFileWriter.h"
#include "core/Persistence.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace topodia::test_support::atomic_save {

namespace fs = std::filesystem;
using persistence::ProjectParser;
using persistence::ProjectWriter;
using persistence::detail::FileStep;
using persistence::detail::writeAtomicFile;

struct TestFiles {
    fs::path dir = fs::temp_directory_path() /
        ("topodia_atomic_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path project = dir / fs::u8path(u8"京沪線・しおかぜ.tdproj");
    fs::path backup = fs::u8path(project.u8string() + ".bak");
    fs::path recovery = fs::u8path(ProjectWriter::recoveryFilePath(project.u8string()));

    TestFiles() {
        const bool created = fs::create_directory(dir);
        assert(created);
    }

    ~TestFiles() {
        std::error_code error;
        fs::remove_all(dir, error);
        assert(!error);
    }

    void expectCount(int count) const {
        const auto actual = std::distance(fs::directory_iterator(dir), fs::directory_iterator{});
        assert(actual == count);
    }
};

inline core::ProjectDocument revision(const std::string& name) {
    core::ProjectDocument doc;
    core::NetworkLayout layout;
    layout.id = "main";
    layout.name = name;
    doc.networkLayouts.emplace(layout.id, layout);
    return doc;
}

inline std::string serialized(const core::ProjectDocument& doc) {
    auto result = ProjectWriter::serializeToString(doc);
    assert(result.success);
    return std::move(result.value);
}

inline void seedFile(const fs::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary);
    output << bytes;
    output.close();
    assert(output.good());
}

inline void expectBytes(const fs::path& path, const std::string& expected) {
    std::ifstream input(path, std::ios::binary);
    assert(input.is_open());
    const std::string actual(std::istreambuf_iterator<char>{input}, {});
    assert(!input.bad() && actual == expected);
}

inline void expectProject(const fs::path& path, const std::string& expected) {
    expectBytes(path, expected);
    const auto parsed = ProjectParser::loadFromFile(path.u8string());
    assert(parsed.success);
}

inline void checkGenerations() {
    TestFiles files;
    const auto path = files.project.u8string();
    const auto legacy = fs::u8path(path + ".tmp");
    const auto abandoned = files.dir / ".td-save-10-0.tmp";
    seedFile(legacy, "older process");
    seedFile(abandoned, "abandoned");
    std::string previous;
    for (int generation = 0; generation <= 3; ++generation) {
        const auto doc = revision(u8"上り列车" + std::to_string(generation));
        const auto saved = ProjectWriter::saveToFile(doc, path);
        assert(saved.success);
        if (!generation) {
            assert(!fs::exists(files.backup));
        } else {
            expectProject(files.backup, previous);
        }
        previous = serialized(doc);
        expectProject(files.project, previous);
        expectBytes(legacy, "older process");
        expectBytes(abandoned, "abandoned");
    }
    files.expectCount(4);
    const auto withoutBackup = ProjectWriter::saveToFile(revision("manual"), path, false);
    assert(withoutBackup.success);
    expectProject(files.backup, serialized(revision(u8"上り列车2")));
    expectProject(files.project, serialized(revision("manual")));
    const auto nested = files.dir / fs::u8path(u8"新目录/支線.tdproj");
    const auto saved = ProjectWriter::saveToFile(revision("new"), nested.u8string());
    assert(saved.success);
    expectProject(nested, serialized(revision("new")));
}

inline void checkDirectories() {
    TestFiles files;
    const auto path = files.project.u8string();
    const auto doc = revision("old project");
    const auto original = ProjectWriter::saveToFile(doc, path);
    assert(original.success);
    const auto blocked = ProjectWriter::saveToFile(doc, (files.project / "child").u8string());
    assert(!blocked.success);
    for (const auto& directory : {files.backup, files.recovery, files.dir / "another.tdproj"}) {
        const bool created = fs::create_directory(directory);
        assert(created);
        const auto saved = directory == files.recovery
            ? ProjectWriter::saveRecoverySnapshot(doc, path)
            : ProjectWriter::saveToFile(revision("new"), directory == files.backup ? path : directory.u8string());
        assert(!saved.success);
        assert(fs::is_directory(directory) && fs::is_empty(directory));
        expectProject(files.project, serialized(doc));
    }
    files.expectCount(4);
}

inline void checkConcurrentChanges() {
    TestFiles files;
    const auto incoming = serialized(revision("incoming"));
    const auto external = serialized(revision("other writer"));
    const auto path = files.project.u8string();
    const auto appeared = writeAtomicFile(path, incoming, true, [&](FileStep step, const fs::path&) {
        if (step == FileStep::Replace) seedFile(files.project, external);
        return true;
    });
    assert(!appeared.success && !fs::exists(files.backup));
    expectProject(files.project, external);

    const auto changed = writeAtomicFile(path, incoming, true, [&](FileStep step, const fs::path& destination) {
        if (step == FileStep::Replace && destination == files.project)
            seedFile(files.project, serialized(revision("concurrent change")));
        return true;
    });
    assert(!changed.success);
    expectProject(files.project, serialized(revision("concurrent change")));
    expectProject(files.backup, external);
    files.expectCount(2);
}

inline void checkFailures() {
    // 两份跨块的合法工程。第二次读写时失败，确保已经写入的前缀不会被发布。
    const auto oldProject = serialized(revision(std::string(100000, 'a')));
    const auto incoming = serialized(revision(std::string(100000, 'b')));
    const auto oldBackup = serialized(revision("previous backup"));
    const auto oldSnapshot = serialized(revision("unsaved work"));
    TestFiles files;
    for (const auto& destination : {files.project, files.backup, files.recovery}) {
        const bool snapshot = destination == files.recovery;
        const bool backup = destination == files.backup;
        const auto& target = snapshot ? files.recovery : files.project;
        for (auto stage : {FileStep::Write, FileStep::ReadBackup, FileStep::Flush,
                           FileStep::Close, FileStep::Replace}) {
            if (stage == FileStep::ReadBackup && !backup) continue;
            seedFile(files.project, oldProject);
            seedFile(files.backup, oldBackup);
            seedFile(files.recovery, oldSnapshot);
            const int stopAt = stage == FileStep::Write || stage == FileStep::ReadBackup ? 2 : 1;
            int visits = 0;
            const auto failed = writeAtomicFile(target.u8string(), incoming, !snapshot,
                [&](FileStep step, const fs::path& file) {
                    if (step != stage || file != destination) return true;
                    if (++visits != stopAt) return true;
                    // 在发布点停下，直接检查当下可恢复的正式文件（未执行析构清理）。
                    if (step == FileStep::Replace) {
                        expectProject(files.project, oldProject);
                        expectProject(files.backup, !backup && !snapshot ? oldProject : oldBackup);
                        expectProject(files.recovery, oldSnapshot);
                        files.expectCount(backup ? 5 : 4);
                    }
                    return false;
                });
            assert(!failed.success && visits == stopAt);
            const bool publishedBackup = destination == files.project && stage == FileStep::Replace;
            const auto code = backup ? "IO_BACKUP_FAILED" :
                stage == FileStep::Replace ? "IO_RENAME_FAILED" : "IO_WRITE_FAILED";
            assert(failed.errorCode == code);
            expectProject(files.project, oldProject);
            expectProject(files.backup, publishedBackup ? oldProject : oldBackup);
            expectProject(files.recovery, oldSnapshot);
            files.expectCount(3);
            const auto retry = writeAtomicFile(target.u8string(), incoming, !snapshot);
            assert(retry.success);
            expectProject(files.project, snapshot ? oldProject : incoming);
            expectProject(files.backup, snapshot ? oldBackup : oldProject);
            expectProject(files.recovery, snapshot ? incoming : oldSnapshot);
            files.expectCount(3);
        }
    }
}

inline void run() {
    checkGenerations();
    checkDirectories();
    checkConcurrentChanges();
    std::cout << "Atomic save: UTF-8, three generations, stale files, directories and concurrent changes passed!\n";
    checkFailures();
    std::cout << "Atomic save: partial I/O, flush, close, pre-replace stops and retry passed for all three files!\n";
}

}  // namespace topodia::test_support::atomic_save
