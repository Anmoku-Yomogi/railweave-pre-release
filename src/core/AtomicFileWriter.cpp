#include "AtomicFileWriter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace topodia::persistence::detail {
namespace {

namespace fs = std::filesystem;
using core::OperationResult;
constexpr std::size_t kChunkSize = 64 * 1024;

struct FileState {
    bool exists = false;
    std::uintmax_t size = 0;
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION info{};
#else
    struct stat info{};
#endif

    bool sameFile(const FileState& other) const {
#ifdef _WIN32
        return info.dwVolumeSerialNumber == other.info.dwVolumeSerialNumber &&
               info.nFileIndexHigh == other.info.nFileIndexHigh &&
               info.nFileIndexLow == other.info.nFileIndexLow;
#else
        return info.st_dev == other.info.st_dev && info.st_ino == other.info.st_ino;
#endif
    }

    bool unchanged(const FileState& other) const {
        if (!exists || !other.exists) return exists == other.exists;
        if (size != other.size || !sameFile(other)) return false;
#ifdef _WIN32
        return CompareFileTime(&info.ftLastWriteTime, &other.info.ftLastWriteTime) == 0;
#elif defined(__APPLE__)
        return info.st_mtimespec.tv_sec == other.info.st_mtimespec.tv_sec &&
               info.st_mtimespec.tv_nsec == other.info.st_mtimespec.tv_nsec;
#else
        return info.st_mtim.tv_sec == other.info.st_mtim.tv_sec &&
               info.st_mtim.tv_nsec == other.info.st_mtim.tv_nsec;
#endif
    }
};

struct NativeFile {
    NativeFile() = default;
    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;
    ~NativeFile() { close(); }

#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;

    bool close() {
        return handle == INVALID_HANDLE_VALUE ||
               CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
    }

    bool inspect(FileState& state) const {
        auto& info = state.info;
        if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return false;
        state.exists = true;
        state.size = (std::uintmax_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        return true;
    }
#else
    int handle = -1;

    bool close() { return handle == -1 || ::close(std::exchange(handle, -1)) == 0; }

    bool inspect(FileState& state) const {
        if (::fstat(handle, &state.info) != 0 || !S_ISREG(state.info.st_mode)) return false;
        state.exists = true;
        state.size = state.info.st_size;
        return true;
    }
#endif
};

// 仅接受普通文件或明确的文件不存在。尤其不能把权限错误、目录、悬空链接当成首次保存。
bool queryFile(const fs::path& path, FileState& state) {
#ifdef _WIN32
    NativeFile file;
    file.handle = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    return file.inspect(state) && file.close();
#else
    if (::lstat(path.c_str(), &state.info) != 0) return errno == ENOENT;
    if (!S_ISREG(state.info.st_mode)) return false;
    state.exists = true;
    state.size = state.info.st_size;
    return true;
#endif
}

bool unchangedAt(const fs::path& path, const FileState& original) {
    FileState current;
    return queryFile(path, current) && original.unchanged(current);
}

class StagedFile {
public:
    StagedFile(fs::path destination, const FileCheck& check)
        : destination_(std::move(destination)), check_(check) {}

    ~StagedFile() {
        file_.close();
        if (temporary_.empty()) return;
        FileState current;
        if (queryFile(temporary_, current) && current.exists && identity_.sameFile(current)) {
            std::error_code ignored;
            fs::remove(temporary_, ignored);
        }
    }

    bool create(const fs::path& permissionsFrom) {
#ifdef _WIN32
        // 已有文件沿用其访问控制。首次生成备份时参照源文件，不更改原件权限。
        SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
        std::vector<unsigned char> descriptor;
        if (!permissionsFrom.empty()) {
            DWORD needed = 0;
            GetFileSecurityW(permissionsFrom.c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &needed);
            if (!needed) return false;
            descriptor.resize(needed);
            if (!GetFileSecurityW(permissionsFrom.c_str(), DACL_SECURITY_INFORMATION,
                                  descriptor.data(), needed, &needed)) return false;
            attributes.lpSecurityDescriptor = descriptor.data();
        }
#else
        (void)permissionsFrom;
#endif
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 64; ++attempt) {
            auto candidate = destination_.parent_path() /
                (".td-save-" + std::to_string(stamp) + "-" + std::to_string(attempt) + ".tmp");
#ifdef _WIN32
            file_.handle = CreateFileW(candidate.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, &attributes,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file_.handle == INVALID_HANDLE_VALUE) {
                if (GetLastError() == ERROR_FILE_EXISTS) continue;
                return false;
            }
#else
            file_.handle = ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
            if (file_.handle == -1) {
                if (errno == EEXIST) continue;
                return false;
            }
#endif
            temporary_ = std::move(candidate);
            return file_.inspect(identity_);
        }
        return false;
    }

    bool write(const char* data, std::size_t remaining) {
        while (remaining) {
            if (!allow(FileStep::Write)) return false;
            const auto count = std::min(remaining, kChunkSize);
#ifdef _WIN32
            DWORD written = 0;
            if (!WriteFile(file_.handle, data, static_cast<DWORD>(count), &written, nullptr) ||
                !written) return false;
#else
            const auto written = ::write(file_.handle, data, count);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return false;
#endif
            remaining -= written;
            data += written;
        }
        return true;
    }

    bool finish(std::uintmax_t expectedSize) {
        FileState written;
        if (!file_.inspect(written) || written.size != expectedSize || !allow(FileStep::Flush))
            return false;
#ifdef _WIN32
        if (!FlushFileBuffers(file_.handle)) return false;
#else
        if (::fsync(file_.handle) != 0) return false;
#endif
        return file_.close() && allow(FileStep::Close) && queryFile(temporary_, finished_) &&
               finished_.exists && identity_.sameFile(finished_) && finished_.size == expectedSize;
    }

    bool publish(const FileState& original) {
        if (!allow(FileStep::Replace) || !unchangedAt(temporary_, finished_) ||
            !unchangedAt(destination_, original)) return false;
#ifdef _WIN32
        // 同目录改名，不启用跨卷复制。首次发布不覆盖中途出现的目标。
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (original.exists ? MOVEFILE_REPLACE_EXISTING : 0);
        if (!MoveFileExW(temporary_.c_str(), destination_.c_str(), flags)) return false;
#else
        // link 原子地占用空缺文件名，成功后析构仅移除临时名。
        if (!original.exists) return ::link(temporary_.c_str(), destination_.c_str()) == 0;
        if (::rename(temporary_.c_str(), destination_.c_str()) != 0) return false;
#endif
        temporary_.clear();
        return true;
    }

private:
    bool allow(FileStep step) const { return !check_ || check_(step, destination_); }

    fs::path destination_;
    const FileCheck& check_;
    NativeFile file_;
    fs::path temporary_;
    FileState identity_;
    FileState finished_;
};

bool copyBackup(const fs::path& source, const FileState& original,
                const fs::path& backup, const FileCheck& check) {
    FileState previous;
    if (!queryFile(backup, previous)) return false;

    NativeFile input;
#ifdef _WIN32
    input.handle = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
#else
    input.handle = ::open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
#endif
    FileState opened;
    if (!input.inspect(opened) || !original.unchanged(opened)) return false;

    StagedFile staged(backup, check);
    if (!staged.create(previous.exists ? backup : source)) return false;
    std::array<char, kChunkSize> buffer;
    std::uintmax_t copied = 0;
    for (;;) {
        if (check && !check(FileStep::ReadBackup, backup)) return false;
#ifdef _WIN32
        DWORD count = 0;
        if (!ReadFile(input.handle, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
            return false;
#else
        const auto count = ::read(input.handle, buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return false;
#endif
        if (count == 0) break;
        copied += count;
        if (copied > original.size || !staged.write(buffer.data(), count)) return false;
    }
    return copied == original.size && input.close() && staged.finish(original.size) &&
           unchangedAt(source, original) && staged.publish(previous);
}

}  // namespace

OperationResult<void> writeAtomicFile(const std::string& targetPath,
                                      const std::string& content,
                                      bool createBackup,
                                      const FileCheck& check) {
    if (targetPath.empty() || targetPath.find('\0') != std::string::npos)
        return OperationResult<void>::fail("INVALID_PATH", "Invalid target file path.");
    const auto target = fs::u8path(targetPath);
    const auto parent = target.parent_path();
    std::error_code error;
    if (!parent.empty()) fs::create_directories(parent, error);
    if (error) {
        return OperationResult<void>::fail("IO_CREATE_DIR_FAILED",
                                           "Cannot create save directory: " + parent.u8string());
    }

    FileState original;
    if (!queryFile(target, original))
        return OperationResult<void>::fail("IO_OPEN_FAILED", "Cannot inspect regular file: " + targetPath);
    StagedFile staged(target, check);
    if (!staged.create(original.exists ? target : fs::path{}))
        return OperationResult<void>::fail("IO_OPEN_FAILED", "Cannot create temporary file for: " + targetPath);
    if (!staged.write(content.data(), content.size()) || !staged.finish(content.size()))
        return OperationResult<void>::fail("IO_WRITE_FAILED",
                                           "Cannot finish temporary file. Check free space: " + targetPath);

    // 两个独立提交点。工程替换失败时保留已发布的原件副本，不回滚或删除。
    if (createBackup && original.exists) {
        const auto backup = fs::u8path(targetPath + ".bak");
        if (!copyBackup(target, original, backup, check))
            return OperationResult<void>::fail("IO_BACKUP_FAILED",
                "Cannot update backup. Check file use, permissions and free space: " + backup.u8string());
    }
    if (!staged.publish(original))
        return OperationResult<void>::fail("IO_RENAME_FAILED",
            "Cannot publish file. Check for other writers or open handles: " + targetPath);
    return OperationResult<void>::ok();
}

}  // namespace topodia::persistence::detail
