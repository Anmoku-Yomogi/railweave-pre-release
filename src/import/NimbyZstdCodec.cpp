#include "import/NimbyZstdCodec.h"

#include "import/NimbyBinaryUtils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace topodia::import {

namespace {

namespace fs = std::filesystem;

constexpr std::array<uint8_t, 4> kZstdMagic = {0x28, 0xB5, 0x2F, 0xFD};
constexpr std::array<uint8_t, 12> kVerified11910Header = {
    0x4E, 0x4D, 0x42, 0x59, 0x02, 0x00, 0x01, 0x00, 0x13, 0x00, 0x0A, 0x00};
constexpr std::array<uint8_t, 12> kVerified1205Header = {
    0x4E, 0x4D, 0x42, 0x59, 0x02, 0x00, 0x01, 0x00, 0x14, 0x00, 0x05, 0x00};

using binary::pathFromUtf8;

constexpr std::size_t kMaxDecompressedSize = 512ULL * 1024 * 1024;

constexpr bool canAppendDecompressedBytes(std::size_t current, std::size_t additional) {
    return current <= kMaxDecompressedSize && additional <= kMaxDecompressedSize - current;
}

static_assert(canAppendDecompressedBytes(kMaxDecompressedSize - 1, 1));
static_assert(!canAppendDecompressedBytes(kMaxDecompressedSize, 1));

struct ZstdApi {
    using GetFrameSizeFn = unsigned long long (*)(const void* src, std::size_t srcSize);
    using DecompressFn =
        std::size_t (*)(void* dst, std::size_t dstCapacity, const void* src, std::size_t compressedSize);
    using CompressBoundFn = std::size_t (*)(std::size_t srcSize);
    using CompressFn =
        std::size_t (*)(void* dst, std::size_t dstCapacity, const void* src, std::size_t srcSize, int compressionLevel);
    using IsErrorFn = unsigned int (*)(std::size_t code);
    using GetErrorNameFn = const char* (*)(std::size_t code);

    struct InBuffer {
        const void* src;
        std::size_t size;
        std::size_t pos;
    };
    struct OutBuffer {
        void* dst;
        std::size_t size;
        std::size_t pos;
    };
    using CreateDStreamFn = void* (*)();
    using FreeDStreamFn = std::size_t (*)(void* zds);
    using InitDStreamFn = std::size_t (*)(void* zds);
    using DecompressStreamFn = std::size_t (*)(void* zds, OutBuffer* output, InBuffer* input);

    GetFrameSizeFn getFrameContentSize = nullptr;
    DecompressFn decompress = nullptr;
    CompressBoundFn compressBound = nullptr;
    CompressFn compress = nullptr;
    IsErrorFn isError = nullptr;
    GetErrorNameFn getErrorName = nullptr;
    CreateDStreamFn createDStream = nullptr;
    FreeDStreamFn freeDStream = nullptr;
    InitDStreamFn initDStream = nullptr;
    DecompressStreamFn decompressStream = nullptr;

    bool loaded() const {
        return getFrameContentSize && decompress && isError && getErrorName;
    }

    bool canCompress() const {
        return compressBound && compress && isError && getErrorName;
    }
};

std::mutex& zstdMutex() {
    static std::mutex mtx;
    return mtx;
}

std::string& zstdSearchHintStorage() {
    static std::string hint;
    return hint;
}

#ifdef _WIN32
template <typename FnPtr>
bool loadWinSymbol(HMODULE mod, const char* name, FnPtr& out) {
    FARPROC proc = GetProcAddress(mod, name);
    if (!proc) return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(proc);
    static_assert(sizeof(addr) == sizeof(out));
    std::memcpy(&out, &addr, sizeof(out));
    return true;
}

bool tryLoadZstdFromHandle(HMODULE mod, ZstdApi& api) {
    if (!mod) return false;
    ZstdApi tmp;
    if (!loadWinSymbol(mod, "ZSTD_getFrameContentSize", tmp.getFrameContentSize) ||
        !loadWinSymbol(mod, "ZSTD_decompress", tmp.decompress) ||
        !loadWinSymbol(mod, "ZSTD_isError", tmp.isError) ||
        !loadWinSymbol(mod, "ZSTD_getErrorName", tmp.getErrorName)) {
        return false;
    }
    loadWinSymbol(mod, "ZSTD_compressBound", tmp.compressBound);
    loadWinSymbol(mod, "ZSTD_compress", tmp.compress);
    loadWinSymbol(mod, "ZSTD_createDStream", tmp.createDStream);
    loadWinSymbol(mod, "ZSTD_freeDStream", tmp.freeDStream);
    loadWinSymbol(mod, "ZSTD_initDStream", tmp.initDStream);
    loadWinSymbol(mod, "ZSTD_decompressStream", tmp.decompressStream);
    api = tmp;
    return true;
}

bool ensureZstdApi(ZstdApi& apiOut, std::string& errOut) {
    std::lock_guard<std::mutex> lock(zstdMutex());
    static ZstdApi cached;
    if (cached.loaded()) {
        apiOut = cached;
        return true;
    }

    std::vector<std::wstring> candidates;
    auto pushUtf8Candidate = [&](const std::string& p) {
        if (!p.empty()) {
            candidates.push_back(pathFromUtf8(p).wstring());
        }
    };
    pushUtf8Candidate(zstdSearchHintStorage());
    if (const char* envLib = std::getenv("NIMBY_LIBZSTD")) {
        pushUtf8Candidate(envLib);
    }

    wchar_t exeBuf[MAX_PATH] = {};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (exeLen > 0 && exeLen < MAX_PATH) {
        const fs::path exeDir = fs::path(exeBuf).parent_path();
        candidates.push_back((exeDir / L"libzstd.dll").wstring());
        candidates.push_back((exeDir / L"zstd.dll").wstring());
        candidates.push_back((exeDir.parent_path() / L"src/import/nimbySavesParser/src/libzstd.dll").wstring());
    }
    candidates.push_back(L"src\\import\\nimbySavesParser\\src\\libzstd.dll");
    candidates.push_back(L"D:\\CODE\\C\\msys\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\msys64\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\Program Files\\Git\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\Program Files (x86)\\Git\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"libzstd.dll");
    candidates.push_back(L"zstd.dll");

    for (const auto& wpath : candidates) {
        HMODULE mod = LoadLibraryW(wpath.c_str());
        if (tryLoadZstdFromHandle(mod, cached)) {
            apiOut = cached;
            return true;
        }
        if (mod) {
            FreeLibrary(mod);
        }
    }

    errOut = "未找到可用的 libzstd.dll 运行库（可设置环境变量 NIMBY_LIBZSTD 或将 libzstd.dll 置于程序目录）。";
    return false;
}
#else
template <typename FnPtr>
bool loadPosixSymbol(void* handle, const char* name, FnPtr& out) {
    void* sym = dlsym(handle, name);
    if (!sym) return false;
    std::memcpy(&out, &sym, sizeof(out));
    return true;
}

bool ensureZstdApi(ZstdApi& apiOut, std::string& errOut) {
    std::lock_guard<std::mutex> lock(zstdMutex());
    static ZstdApi cached;
    if (cached.loaded()) {
        apiOut = cached;
        return true;
    }

    std::vector<std::string> candidates;
    if (!zstdSearchHintStorage().empty()) {
        candidates.push_back(zstdSearchHintStorage());
    }
    if (const char* envLib = std::getenv("NIMBY_LIBZSTD")) {
        if (*envLib) candidates.emplace_back(envLib);
    }
    candidates.emplace_back("libzstd.so.1");
    candidates.emplace_back("libzstd.so");
    candidates.emplace_back("libzstd.dylib");

    for (const auto& path : candidates) {
        void* h = dlopen(path.c_str(), RTLD_LAZY);
        if (!h) continue;
        ZstdApi tmp;
        if (loadPosixSymbol(h, "ZSTD_getFrameContentSize", tmp.getFrameContentSize) &&
            loadPosixSymbol(h, "ZSTD_decompress", tmp.decompress) &&
            loadPosixSymbol(h, "ZSTD_isError", tmp.isError) &&
            loadPosixSymbol(h, "ZSTD_getErrorName", tmp.getErrorName)) {
            loadPosixSymbol(h, "ZSTD_compressBound", tmp.compressBound);
            loadPosixSymbol(h, "ZSTD_compress", tmp.compress);
            loadPosixSymbol(h, "ZSTD_createDStream", tmp.createDStream);
            loadPosixSymbol(h, "ZSTD_freeDStream", tmp.freeDStream);
            loadPosixSymbol(h, "ZSTD_initDStream", tmp.initDStream);
            loadPosixSymbol(h, "ZSTD_decompressStream", tmp.decompressStream);
            cached = tmp;
            apiOut = cached;
            return true;
        }
        dlclose(h);
    }

    errOut = "未找到可用的 libzstd 共享库（可安装 libzstd 或设置 NIMBY_LIBZSTD）。";
    return false;
}
#endif

uint64_t fnv1a64Update(uint64_t hash, const uint8_t* data, std::size_t len) {
    constexpr uint64_t kPrime = 1099511628211ULL;
    for (std::size_t i = 0; i < len; ++i) {
        hash ^= static_cast<uint64_t>(data[i]);
        hash *= kPrime;
    }
    return hash;
}

}  // namespace

void setNimbyZstdSearchHint(const std::string& extraLibHint) {
    if (extraLibHint.empty()) return;
    std::lock_guard<std::mutex> lock(zstdMutex());
    zstdSearchHintStorage() = extraLibHint;
}

bool decompressZstdFrame(const uint8_t* src,
                         std::size_t srcSize,
                         std::vector<uint8_t>& out,
                         std::string& errorMessage) {
    out.clear();
    errorMessage.clear();
    if (!src || srcSize < 4) {
        errorMessage = "输入的 Zstd 数据为空或长度不足。";
        return false;
    }

    ZstdApi api;
    if (!ensureZstdApi(api, errorMessage)) {
        return false;
    }

    constexpr unsigned long long kContentSizeUnknown = std::numeric_limits<unsigned long long>::max();
    constexpr unsigned long long kContentSizeError = std::numeric_limits<unsigned long long>::max() - 1ULL;
    const unsigned long long contentSize = api.getFrameContentSize(src, srcSize);
    if (contentSize == kContentSizeError) {
        errorMessage = "Zstd 帧头损坏，无法解析存档数据。";
        return false;
    }

    if (contentSize != kContentSizeUnknown) {
        if (contentSize > kMaxDecompressedSize) {
            errorMessage = "存档解压后体积超过 512 MB 安全上限。";
            return false;
        }
        out.resize(static_cast<std::size_t>(contentSize));
        const std::size_t actual = api.decompress(out.data(), out.size(), src, srcSize);
        if (api.isError(actual)) {
            errorMessage = std::string("Zstd 解压失败: ") + api.getErrorName(actual);
            out.clear();
            return false;
        }
        out.resize(actual);
        return true;
    }

    if (!api.createDStream || !api.initDStream || !api.decompressStream || !api.freeDStream) {
        errorMessage = "Zstd 帧未声明解压大小且运行时不支持流式解压。";
        return false;
    }

    const std::unique_ptr<void, ZstdApi::FreeDStreamFn> zds(api.createDStream(), api.freeDStream);
    if (!zds) {
        errorMessage = "无法分配 Zstd 解压流上下文。";
        return false;
    }
    const std::size_t initRes = api.initDStream(zds.get());
    if (api.isError(initRes)) {
        errorMessage = std::string("Zstd 流初始化失败: ") + api.getErrorName(initRes);
        return false;
    }

    std::vector<uint8_t> chunk(1024 * 1024);
    ZstdApi::InBuffer inBuf{src, srcSize, 0};
    while (true) {
        const std::size_t previousInputPos = inBuf.pos;
        ZstdApi::OutBuffer outBuf{chunk.data(), chunk.size(), 0};
        const std::size_t ret = api.decompressStream(zds.get(), &outBuf, &inBuf);
        if (api.isError(ret)) {
            errorMessage = std::string("Zstd 流式解压失败: ") + api.getErrorName(ret);
            break;
        }
        if (!canAppendDecompressedBytes(out.size(), outBuf.pos)) {
            errorMessage = "存档解压后体积超过 512 MB 安全上限。";
            break;
        }
        out.insert(out.end(), chunk.data(), chunk.data() + outBuf.pos);
        if (ret == 0) return true;

        // 输出缓冲区写满时，解码器可能还有待排出的数据。仅返回 0 表示当前帧完整结束。
        if (inBuf.pos == inBuf.size && outBuf.pos < outBuf.size) {
            errorMessage = "Zstd 数据帧被截断，存档不完整。";
            break;
        }
        if (inBuf.pos == previousInputPos && outBuf.pos == 0) {
            errorMessage = "Zstd 流式解压无法继续，未消耗输入也未产生输出。";
            break;
        }
    }
    out.clear();
    return false;
}

bool compressZstdFrame(const uint8_t* src,
                       std::size_t srcSize,
                       int compressionLevel,
                       std::vector<uint8_t>& out,
                       std::string& errorMessage) {
    out.clear();
    errorMessage.clear();
    if (!src && srcSize > 0) {
        errorMessage = "输入压缩数据指针为空。";
        return false;
    }

    ZstdApi api;
    if (!ensureZstdApi(api, errorMessage)) {
        return false;
    }
    if (!api.canCompress()) {
        errorMessage = "当前加载的 libzstd 缺少 ZSTD_compressBound / ZSTD_compress 导出符号。";
        return false;
    }

    const std::size_t bound = api.compressBound(srcSize);
    if (api.isError(bound)) {
        errorMessage = std::string("Zstd 压缩缓冲区估算失败: ") + api.getErrorName(bound);
        return false;
    }
    out.resize(bound);
    static const uint8_t kEmptyByte = 0;
    const void* srcPtr = (srcSize > 0) ? static_cast<const void*>(src)
                                       : static_cast<const void*>(&kEmptyByte);
    const std::size_t written = api.compress(out.data(), out.size(), srcPtr, srcSize, compressionLevel);
    if (api.isError(written)) {
        errorMessage = std::string("Zstd 压缩失败: ") + api.getErrorName(written);
        out.clear();
        return false;
    }
    out.resize(written);
    return true;
}

std::size_t findZstdFrameOffset(const std::vector<uint8_t>& fileBytes) {
    if (fileBytes.size() < kZstdMagic.size()) {
        return std::string::npos;
    }
    const auto it = std::search(fileBytes.begin(), fileBytes.end(),
                                kZstdMagic.begin(), kZstdMagic.end());
    if (it == fileBytes.end()) {
        return std::string::npos;
    }
    return static_cast<std::size_t>(it - fileBytes.begin());
}

bool isVerified11910Header(const std::vector<uint8_t>& fileBytes) {
    if (fileBytes.size() < kVerified11910Header.size()) {
        return false;
    }
    return std::equal(kVerified11910Header.begin(), kVerified11910Header.end(), fileBytes.begin());
}

bool isVerified1205Header(const std::vector<uint8_t>& fileBytes) {
    return fileBytes.size() >= kVerified1205Header.size() &&
           std::equal(kVerified1205Header.begin(), kVerified1205Header.end(), fileBytes.begin());
}

bool isVerifiedSupportedSaveHeader(const std::vector<uint8_t>& fileBytes,
                                   std::string* outRelease) {
    const char* release = nullptr;
    if (isVerified11910Header(fileBytes)) {
        release = "1.19.10";
    } else if (isVerified1205Header(fileBytes)) {
        release = "1.20.5";
    } else {
        return false;
    }
    if (outRelease) {
        *outRelease = release;
    }
    return true;
}

bool computeSaveFileFingerprint(const std::string& utf8Path,
                                std::string& outFingerprint,
                                std::string& errorMessage) {
    outFingerprint.clear();
    errorMessage.clear();
    if (utf8Path.empty()) {
        errorMessage = "存档路径不能为空。";
        return false;
    }

    std::error_code ec;
    fs::path p = pathFromUtf8(utf8Path);
    if (!fs::exists(p, ec) || ec) {
        ec.clear();
        p = fs::path(utf8Path);
        if (!fs::exists(p, ec) || ec) {
            errorMessage = "存档文件不存在: " + utf8Path;
            return false;
        }
    }

    const uintmax_t fileSize = fs::file_size(p, ec);
    if (ec || fileSize == 0) {
        errorMessage = "无法读取存档文件大小或文件为空: " + utf8Path;
        return false;
    }

    const auto ftime = fs::last_write_time(p, ec);
    if (ec) {
        errorMessage = "无法读取存档文件修改时间: " + utf8Path;
        return false;
    }
    const int64_t mtimeTicks = static_cast<int64_t>(ftime.time_since_epoch().count());

    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) {
        errorMessage = "无法打开存档文件: " + utf8Path;
        return false;
    }

    // 读取前 64 KB（足够覆盖 NIMBY 文件头 + Zstd 帧头）
    const std::size_t readLen =
        static_cast<std::size_t>(std::min<uintmax_t>(fileSize, 65536ULL));
    std::vector<uint8_t> headBytes(readLen);
    if (!ifs.read(reinterpret_cast<char*>(headBytes.data()), static_cast<std::streamsize>(readLen))) {
        errorMessage = "读取存档文件头失败: " + utf8Path;
        return false;
    }

    const std::size_t zstdOff = findZstdFrameOffset(headBytes);
    if (zstdOff == std::string::npos) {
        errorMessage = "未在存档文件头部找到 Zstd 帧魔数。";
        return false;
    }

    constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
    uint64_t hash = kFnvOffsetBasis;
    const std::size_t prefixLen = std::min<std::size_t>(headBytes.size(), 64);
    hash = fnv1a64Update(hash, headBytes.data(), prefixLen);
    const std::size_t frameSnippetLen = std::min<std::size_t>(headBytes.size() - zstdOff, 64);
    hash = fnv1a64Update(hash, headBytes.data() + zstdOff, frameSnippetLen);

    std::ostringstream oss;
    oss << "sz=" << fileSize << ";mt=" << mtimeTicks << ";h="
        << std::hex << std::nouppercase << std::setfill('0') << std::setw(16) << hash;
    outFingerprint = oss.str();
    return true;
}

}  // namespace topodia::import
