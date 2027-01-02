#pragma once

#include "AtomicFileWriterTests.h"
#include "core/AtomicFileWriter.h"
#include "core/Persistence.h"

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace topodia::test_support::atomic_interruption {

namespace fs = std::filesystem;
using persistence::ProjectWriter;
using persistence::detail::FileStep;
using persistence::detail::writeAtomicFile;

inline constexpr const char* kChildFlag = "--internal-atomic-interruption-child";
inline constexpr const char* kProjectFileName = u8"京沪線・しおかぜ.tdproj";
inline constexpr const char* kChineseSpaceSubdir = u8"中断 测试 路径";
inline constexpr const char* kSentinelFileName = ".topodia-atomic-interrupt-sentinel";
inline constexpr const char* kSentinelContent = "TOPODIA_ATOMIC_INTERRUPTION_FIXTURE_V1\n";

inline constexpr int kExitInterrupted = 42;
inline constexpr int kExitCommitted = 43;
inline constexpr int kExitRejected = 91;
inline constexpr int kExitCheckpointMissed = 92;
inline constexpr int kExitWriteFailed = 93;
inline constexpr int kExitTimedOut = 94;

enum class TargetKind { Project, Recovery };
enum class CheckpointFile { None, Project, Backup, Recovery };

struct Scenario {
    const char* name;
    TargetKind target;
    bool createBackup;
    bool afterCommit;
    FileStep step;
    CheckpointFile file;
    int stopAt;
    bool backupPublishedBeforeExit;
    int expectedTempFiles;
    bool useChineseSpaceSubdir;
};

inline const std::array<Scenario, 17>& scenarios() {
    static const std::array<Scenario, 17> kScenarios{{
        {"project_write2", TargetKind::Project, true, false, FileStep::Write, CheckpointFile::Project, 2, false, 1, false},
        {"project_flush", TargetKind::Project, true, false, FileStep::Flush, CheckpointFile::Project, 1, false, 1, false},
        {"project_close", TargetKind::Project, true, false, FileStep::Close, CheckpointFile::Project, 1, false, 1, false},
        {"backup_read2", TargetKind::Project, true, false, FileStep::ReadBackup, CheckpointFile::Backup, 2, false, 2, false},
        {"backup_write2", TargetKind::Project, true, false, FileStep::Write, CheckpointFile::Backup, 2, false, 2, false},
        {"backup_flush", TargetKind::Project, true, false, FileStep::Flush, CheckpointFile::Backup, 1, false, 2, false},
        {"backup_close", TargetKind::Project, true, false, FileStep::Close, CheckpointFile::Backup, 1, false, 2, false},
        {"backup_replace", TargetKind::Project, true, false, FileStep::Replace, CheckpointFile::Backup, 1, false, 2, false},
        {"project_replace", TargetKind::Project, true, false, FileStep::Replace, CheckpointFile::Project, 1, true, 1, false},
        {"project_after_commit", TargetKind::Project, true, true, FileStep::Replace, CheckpointFile::None, 0, true, 0, false},
        {"recovery_write2", TargetKind::Recovery, false, false, FileStep::Write, CheckpointFile::Recovery, 2, false, 1, false},
        {"recovery_flush", TargetKind::Recovery, false, false, FileStep::Flush, CheckpointFile::Recovery, 1, false, 1, false},
        {"recovery_close", TargetKind::Recovery, false, false, FileStep::Close, CheckpointFile::Recovery, 1, false, 1, false},
        {"recovery_replace", TargetKind::Recovery, false, false, FileStep::Replace, CheckpointFile::Recovery, 1, false, 1, false},
        {"recovery_after_commit", TargetKind::Recovery, false, true, FileStep::Replace, CheckpointFile::None, 0, false, 0, false},
        {"project_replace_cn_space", TargetKind::Project, true, false, FileStep::Replace, CheckpointFile::Project, 1, true, 1, true},
        {"project_after_commit_cn_space", TargetKind::Project, true, true, FileStep::Replace, CheckpointFile::None, 0, true, 0, true},
    }};
    return kScenarios;
}

inline const Scenario* findScenario(std::string_view name) {
    for (const auto& scenario : scenarios()) {
        if (name == scenario.name) return &scenario;
    }
    return nullptr;
}

struct Payloads {
    std::string oldProject = atomic_save::serialized(atomic_save::revision(std::string(100000, 'a')));
    std::string incoming = atomic_save::serialized(atomic_save::revision(std::string(100000, 'b')));
    std::string oldBackup = atomic_save::serialized(atomic_save::revision("previous backup"));
    std::string oldSnapshot = atomic_save::serialized(atomic_save::revision("unsaved work"));
    std::string followUp = atomic_save::serialized(atomic_save::revision("post commit follow-up"));
};

inline const Payloads& payloads() {
    static const Payloads kPayloads{};
    return kPayloads;
}

#ifdef _WIN32

inline constexpr DWORD kChildTimeoutMs = 30000;

struct UniqueHandle {
    HANDLE handle = nullptr;

    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) : handle(h) {}
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    ~UniqueHandle() { reset(); }

    void reset(HANDLE h = nullptr) {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = h;
    }
};

inline bool isRegularNonSymlinkFile(const fs::path& path) {
    std::error_code error;
    return !fs::is_symlink(path, error) && !error && fs::is_regular_file(path, error) && !error;
}

inline bool isAllowedFixtureDir(const fs::path& cwd) {
    std::error_code error;
    fs::path tempRoot = fs::temp_directory_path(error);
    if (error || !fs::is_directory(cwd, error) || error) return false;

    // GetTempPathW 附带末尾分隔符，MinGW 的 equivalent 可能因此误拒同一目录。
    // 仅去掉非根目录的末尾分隔符，仍按目录身份判定。
    if (tempRoot.has_relative_path() && !tempRoot.has_filename()) {
        tempRoot = tempRoot.parent_path();
    }

    const fs::path parent1 = cwd.parent_path();
    const fs::path parent2 = parent1.parent_path();
    fs::path topodiaDir;
    if (!parent1.empty() && fs::equivalent(parent1, tempRoot, error) && !error) {
        topodiaDir = cwd;
    } else {
        error.clear();
        if (!parent2.empty() && fs::equivalent(parent2, tempRoot, error) && !error) {
            topodiaDir = parent1;
        } else {
            return false;
        }
    }

    const std::string dirName = topodiaDir.filename().u8string();
    const std::string prefix = "topodia_atomic_";
    if (dirName.size() <= prefix.size() || dirName.compare(0, prefix.size(), prefix) != 0)
        return false;

    const fs::path sentinel = cwd / kSentinelFileName;
    if (!isRegularNonSymlinkFile(sentinel)) return false;
    std::ifstream input(sentinel, std::ios::binary);
    if (!input.is_open()) return false;
    const std::string content(std::istreambuf_iterator<char>{input}, {});
    return !input.bad() && content == kSentinelContent;
}

inline void checkFixtureGuard() {
    atomic_save::TestFiles files;
    const auto sentinel = files.dir / kSentinelFileName;
    atomic_save::seedFile(sentinel, "invalid sentinel");
    assert(!isAllowedFixtureDir(files.dir));
    atomic_save::seedFile(sentinel, kSentinelContent);
    assert(isAllowedFixtureDir(files.dir));

    const auto tooDeep = files.dir / "nested" / "topodia_atomic_extra";
    const bool created = fs::create_directories(tooDeep);
    assert(created);
    atomic_save::seedFile(tooDeep / kSentinelFileName, kSentinelContent);
    assert(!isAllowedFixtureDir(tooDeep));
    std::cout << "Atomic interruption guard: valid fixture accepted, wrong sentinel and excess depth rejected.\n";
}

inline int runChildScenario(std::string_view scenarioName) {
    const Scenario* scenario = findScenario(scenarioName);
    if (!scenario) std::_Exit(kExitRejected);

    std::error_code error;
    const fs::path cwd = fs::current_path(error);
    if (error || !isAllowedFixtureDir(cwd)) std::_Exit(kExitRejected);

    const fs::path project = fs::u8path((cwd / fs::u8path(kProjectFileName)).u8string());
    const fs::path backup = fs::u8path(project.u8string() + ".bak");
    const fs::path recovery = fs::u8path(ProjectWriter::recoveryFilePath(project.u8string()));
    if (!isRegularNonSymlinkFile(project) || !isRegularNonSymlinkFile(backup) ||
        !isRegularNonSymlinkFile(recovery)) {
        std::_Exit(kExitRejected);
    }

    const fs::path& target = scenario->target == TargetKind::Recovery ? recovery : project;
    const auto& data = payloads();

    if (scenario->afterCommit) {
        const auto result = writeAtomicFile(target.u8string(), data.incoming, scenario->createBackup);
        if (!result.success) std::_Exit(kExitWriteFailed);
        // 立即退出且不执行局部析构，检验成功发布后落盘状态。
        std::_Exit(kExitCommitted);
    }

    const fs::path checkpointPath =
        scenario->file == CheckpointFile::Project ? project :
        scenario->file == CheckpointFile::Backup ? backup :
        scenario->file == CheckpointFile::Recovery ? recovery : fs::path{};

    int visits = 0;
    const auto result = writeAtomicFile(
        target.u8string(),
        data.incoming,
        scenario->createBackup,
        [&](FileStep step, const fs::path& destination) {
            if (step == scenario->step && destination == checkpointPath) {
                if (++visits == scenario->stopAt) {
                    // 真实进程在指定写入检查点立即终止，跳过所有 C++ 局部析构与临时文件清理。
                    std::_Exit(kExitInterrupted);
                }
            }
            return true;
        });
    (void)result;
    std::_Exit(kExitCheckpointMissed);
}

inline std::wstring currentExecutablePath() {
    std::wstring buffer(512, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, &buffer[0], static_cast<DWORD>(buffer.size()));
        assert(len != 0);
        if (len < buffer.size()) {
            buffer.resize(len);
            return buffer;
        }
        assert(buffer.size() < 32768);
        buffer.resize(buffer.size() * 2);
    }
}

inline DWORD launchAndWaitChild(const fs::path& workDir, const char* scenarioName) {
    const std::wstring exePath = currentExecutablePath();
    auto widenAscii = [](const char* text) {
        std::wstring result;
        for (const char* p = text; *p != '\0'; ++p) {
            result.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*p)));
        }
        return result;
    };

    const std::wstring cmdLine =
        L"\"" + exePath + L"\" " + widenAscii(kChildFlag) + L" " + widenAscii(scenarioName);
    std::vector<wchar_t> cmdBuffer(cmdLine.begin(), cmdLine.end());
    cmdBuffer.push_back(L'\0');

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    PROCESS_INFORMATION procInfo{};
    const BOOL started = CreateProcessW(
        exePath.c_str(),
        cmdBuffer.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        workDir.c_str(),
        &startupInfo,
        &procInfo);
    if (!started) {
        std::cerr << "Atomic interruption: CreateProcessW failed for " << scenarioName
                  << " (win32_error=" << GetLastError() << ")\n";
        assert(false);
        std::abort();
    }

    UniqueHandle processHandle(procInfo.hProcess);
    UniqueHandle threadHandle(procInfo.hThread);

    const DWORD waitResult = WaitForSingleObject(processHandle.handle, kChildTimeoutMs);
    if (waitResult != WAIT_OBJECT_0) {
        std::cerr << "Atomic interruption: child timed out or failed wait for " << scenarioName
                  << " (wait_result=" << waitResult << ")\n";
        // 超时仅清理本测试创建的子进程，绝不触及其他进程。
        TerminateProcess(processHandle.handle, static_cast<UINT>(kExitTimedOut));
        WaitForSingleObject(processHandle.handle, 5000);
        assert(false);
        std::abort();
    }

    DWORD exitCode = 0;
    const BOOL gotCode = GetExitCodeProcess(processHandle.handle, &exitCode);
    assert(gotCode != 0);
    return exitCode;
}

inline int countStagedTempFiles(const fs::path& dir) {
    int count = 0;
    const std::string prefix = ".td-save-";
    const std::string suffix = ".tmp";
    for (const auto& entry : fs::directory_iterator(dir)) {
        const std::string name = entry.path().filename().u8string();
        if (name.size() > prefix.size() + suffix.size() &&
            name.compare(0, prefix.size(), prefix) == 0 &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            ++count;
        }
    }
    return count;
}

inline int countDirectoryEntries(const fs::path& dir) {
    return static_cast<int>(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}));
}

inline void runScenario(const Scenario& scenario) {
    const auto& data = payloads();
    assert(data.oldProject.size() > 64 * 1024 && data.incoming.size() > 64 * 1024);
    assert(data.oldProject != data.oldBackup && data.oldProject != data.incoming);

    atomic_save::TestFiles files;
    assert(files.project.filename() == fs::u8path(kProjectFileName));

    fs::path workDir = files.dir;
    fs::path project = files.project;
    fs::path backup = files.backup;
    fs::path recovery = files.recovery;
    if (scenario.useChineseSpaceSubdir) {
        workDir = files.dir / fs::u8path(kChineseSpaceSubdir);
        const bool created = fs::create_directory(workDir);
        assert(created);
        project = workDir / files.project.filename();
        backup = fs::u8path(project.u8string() + ".bak");
        recovery = fs::u8path(ProjectWriter::recoveryFilePath(project.u8string()));
    }

    atomic_save::seedFile(workDir / kSentinelFileName, kSentinelContent);
    atomic_save::seedFile(project, data.oldProject);
    atomic_save::seedFile(backup, data.oldBackup);
    atomic_save::seedFile(recovery, data.oldSnapshot);

    const DWORD exitCode = launchAndWaitChild(workDir, scenario.name);
    const DWORD expectedExit = static_cast<DWORD>(scenario.afterCommit ? kExitCommitted : kExitInterrupted);
    if (exitCode != expectedExit) {
        std::cerr << "Atomic interruption: unexpected child exit code for " << scenario.name
                  << " (actual=" << exitCode << ", expected=" << expectedExit << ")\n";
        assert(false);
        std::abort();
    }

    const bool isRecovery = scenario.target == TargetKind::Recovery;
    if (scenario.afterCommit) {
        atomic_save::expectProject(project, isRecovery ? data.oldProject : data.incoming);
        atomic_save::expectProject(backup, isRecovery ? data.oldBackup : data.oldProject);
        atomic_save::expectProject(recovery, isRecovery ? data.incoming : data.oldSnapshot);
        assert(countStagedTempFiles(workDir) == 0);
        assert(countDirectoryEntries(workDir) == 4);

        const fs::path& target = isRecovery ? recovery : project;
        const auto followUp = writeAtomicFile(target.u8string(), data.followUp, scenario.createBackup);
        assert(followUp.success);
        atomic_save::expectProject(project, isRecovery ? data.oldProject : data.followUp);
        atomic_save::expectProject(backup, isRecovery ? data.oldBackup : data.incoming);
        atomic_save::expectProject(recovery, isRecovery ? data.followUp : data.oldSnapshot);
        assert(countStagedTempFiles(workDir) == 0);
        assert(countDirectoryEntries(workDir) == 4);
        return;
    }

    // 中断后逐字节校验三份正式文件并重新解析：旧备份仅在备份发布点之后才允许变为旧工程。
    atomic_save::expectProject(project, data.oldProject);
    atomic_save::expectProject(backup, scenario.backupPublishedBeforeExit ? data.oldProject : data.oldBackup);
    atomic_save::expectProject(recovery, data.oldSnapshot);

    // 验证子进程 _Exit 确实留下了未清理的临时文件，且不删除残留即可成功重试。
    assert(countStagedTempFiles(workDir) == scenario.expectedTempFiles);
    assert(countDirectoryEntries(workDir) == 4 + scenario.expectedTempFiles);

    const fs::path& target = isRecovery ? recovery : project;
    const auto retry = writeAtomicFile(target.u8string(), data.incoming, scenario.createBackup);
    assert(retry.success);
    atomic_save::expectProject(project, isRecovery ? data.oldProject : data.incoming);
    atomic_save::expectProject(backup, isRecovery ? data.oldBackup : data.oldProject);
    atomic_save::expectProject(recovery, isRecovery ? data.incoming : data.oldSnapshot);
    assert(countStagedTempFiles(workDir) == scenario.expectedTempFiles);
    assert(countDirectoryEntries(workDir) == 4 + scenario.expectedTempFiles);
}

#endif  // _WIN32

inline int maybeRunChild(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) != kChildFlag) return -1;
#ifdef _WIN32
    if (argc != 3) std::_Exit(kExitRejected);
    return runChildScenario(argv[2]);
#else
    std::cerr << "Atomic interruption child mode is Windows-only.\n";
    return kExitRejected;
#endif
}

inline void run() {
#ifdef _WIN32
    checkFixtureGuard();
    const auto& all = scenarios();
    for (const auto& scenario : all) {
        runScenario(scenario);
    }
    std::cout << "Atomic interruption (Windows real-process): passed=" << all.size()
              << " scenarios (multi-chunk write, flush, close, backup read/write/flush/close/replace,"
              << " post-backup project replace, recovery replace, post-commit, Chinese/space path,"
              << " residue-tolerant retry; process termination only, does not claim physical power-loss proof).\n";
#else
    std::cout << "Atomic interruption: skipped (Windows real-process test only; non-Windows build).\n";
#endif
}

}  // namespace topodia::test_support::atomic_interruption
