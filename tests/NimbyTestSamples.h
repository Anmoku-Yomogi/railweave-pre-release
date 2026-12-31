#pragma once

#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <string>
#include <system_error>

namespace topodia::test_support {

inline constexpr int kRealSaveConfigErrorExitCode = 2;
inline constexpr int kRealSaveBlockedExitCode = 3;
inline constexpr int kRealSaveOptionalAllSkippedExitCode = 77;

enum class RealSaveMode {
    Default,
    Required,
    Optional,
};

enum class RealSaveSample {
    Kyushu,
    Shikoku,
    Japan,
};

enum class RealSavePathSource {
    CmakeDefault,
    EnvOverride,
};

enum class RealSaveBranchDecision {
    Run,
    Skip,
    Blocked,
};

struct RealSaveConfig {
    bool valid = true;
    std::string errorEnvName;
    std::string errorRawValue;
    std::string errorMessage;
    RealSaveMode mode = RealSaveMode::Default;
    bool hasOverrideDir = false;
    std::filesystem::path overrideDir;
    std::string overrideDirUtf8;
};

struct ResolvedRealSave {
    RealSaveSample sample = RealSaveSample::Kyushu;
    const char* sampleKey = "";
    const char* fileNameUtf8 = "";
    RealSavePathSource source = RealSavePathSource::CmakeDefault;
    std::filesystem::path filePath;
    std::string pathUtf8;
    bool exists = false;
};

struct RealSaveRunSummary {
    int passedCount = 0;
    int skippedCount = 0;
    int blockedCount = 0;
};

inline const char* realSaveModeName(RealSaveMode mode) {
    switch (mode) {
    case RealSaveMode::Default:
        return "default";
    case RealSaveMode::Required:
        return "required";
    case RealSaveMode::Optional:
        return "optional";
    }
    return "unknown";
}

inline const char* realSaveSourceName(RealSavePathSource source) {
    switch (source) {
    case RealSavePathSource::CmakeDefault:
        return "cmake_default";
    case RealSavePathSource::EnvOverride:
        return "env_override";
    }
    return "unknown";
}

inline const char* realSaveSampleKey(RealSaveSample sample) {
    switch (sample) {
    case RealSaveSample::Kyushu:
        return "kyushu";
    case RealSaveSample::Shikoku:
        return "shikoku";
    case RealSaveSample::Japan:
        return "japan";
    }
    return "unknown";
}

inline const char* realSaveFileNameUtf8(RealSaveSample sample) {
    switch (sample) {
    case RealSaveSample::Kyushu:
        return "九州聯合客運鉄道.nimbyrails5";
    case RealSaveSample::Shikoku:
        return "JR四国.nimbyrails5";
    case RealSaveSample::Japan:
        return "全日本.nimbyrails5";
    }
    return "";
}

inline std::string asciiToLowerCopy(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}

inline std::filesystem::path readEnvironmentPath(const char* utf8Name,
                                                 const wchar_t* wideName,
                                                 bool& outIsSet) {
    outIsSet = false;
#if defined(_MSC_VER)
    (void)utf8Name;
    wchar_t* wideBuffer = nullptr;
    std::size_t wideLength = 0;
    if (_wdupenv_s(&wideBuffer, &wideLength, wideName) != 0 || wideBuffer == nullptr) {
        return {};
    }
    std::filesystem::path result;
    if (wideBuffer[0] != L'\0') {
        result = std::filesystem::path(wideBuffer);
        outIsSet = true;
    }
    std::free(wideBuffer);
    return result;
#elif defined(_WIN32)
    (void)utf8Name;
    const wchar_t* wideValue = _wgetenv(wideName);
    if (wideValue == nullptr || wideValue[0] == L'\0') {
        return {};
    }
    outIsSet = true;
    return std::filesystem::path(wideValue);
#else
    (void)wideName;
    const char* rawValue = std::getenv(utf8Name);
    if (rawValue == nullptr || rawValue[0] == '\0') {
        return {};
    }
    outIsSet = true;
    return std::filesystem::u8path(rawValue);
#endif
}

inline std::filesystem::path defaultKyushuSavePath() {
#ifdef TOPODIA_NIMBY_TEST_SAVE
    const std::string configuredPath(TOPODIA_NIMBY_TEST_SAVE);
    if (!configuredPath.empty()) {
        return std::filesystem::u8path(configuredPath);
    }
#endif
    return {};
}

inline std::string zstdSearchHintUtf8() {
#ifdef TOPODIA_NIMBY_ZSTD_HINT
    return std::string(TOPODIA_NIMBY_ZSTD_HINT);
#else
    return {};
#endif
}

inline RealSaveConfig loadRealSaveConfig() {
    RealSaveConfig config;

    bool hasModeEnv = false;
    const std::filesystem::path modePath =
        readEnvironmentPath("TOPODIA_REAL_SAVE_MODE", L"TOPODIA_REAL_SAVE_MODE", hasModeEnv);
    if (hasModeEnv) {
        const std::string rawModeUtf8 = modePath.u8string();
        const std::string normalizedMode = asciiToLowerCopy(rawModeUtf8);
        if (normalizedMode == "required") {
            config.mode = RealSaveMode::Required;
        } else if (normalizedMode == "optional") {
            config.mode = RealSaveMode::Optional;
        } else {
            config.valid = false;
            config.errorEnvName = "TOPODIA_REAL_SAVE_MODE";
            config.errorRawValue = rawModeUtf8;
            config.errorMessage = "Unsupported value; expected 'required', 'optional', or unset";
            return config;
        }
    }

    bool hasDirEnv = false;
    const std::filesystem::path overrideDirPath =
        readEnvironmentPath("TOPODIA_TEST_SAVE_DIR", L"TOPODIA_TEST_SAVE_DIR", hasDirEnv);
    if (hasDirEnv) {
        const std::string overrideDirUtf8 = overrideDirPath.u8string();
        if (!overrideDirPath.is_absolute()) {
            config.valid = false;
            config.errorEnvName = "TOPODIA_TEST_SAVE_DIR";
            config.errorRawValue = overrideDirUtf8;
            config.errorMessage = "Override directory must be an absolute path";
            return config;
        }
        config.hasOverrideDir = true;
        config.overrideDir = overrideDirPath;
        config.overrideDirUtf8 = overrideDirUtf8;
    }

    return config;
}

inline ResolvedRealSave resolveRealSave(const RealSaveConfig& config, RealSaveSample sample) {
    ResolvedRealSave resolved;
    resolved.sample = sample;
    resolved.sampleKey = realSaveSampleKey(sample);
    resolved.fileNameUtf8 = realSaveFileNameUtf8(sample);

    if (config.hasOverrideDir) {
        resolved.source = RealSavePathSource::EnvOverride;
        resolved.filePath = config.overrideDir / std::filesystem::u8path(resolved.fileNameUtf8);
    } else {
        resolved.source = RealSavePathSource::CmakeDefault;
        const std::filesystem::path kyushuAnchor = defaultKyushuSavePath();
        if (!kyushuAnchor.empty()) {
            if (sample == RealSaveSample::Kyushu) {
                resolved.filePath = kyushuAnchor;
            } else {
                resolved.filePath =
                    kyushuAnchor.parent_path() / std::filesystem::u8path(resolved.fileNameUtf8);
            }
        }
    }

    resolved.pathUtf8 = resolved.filePath.u8string();
    std::error_code statusError;
    resolved.exists = !resolved.filePath.empty() &&
                      std::filesystem::is_regular_file(resolved.filePath, statusError) &&
                      !statusError;
    return resolved;
}

inline void logRealSaveConfigError(const RealSaveConfig& config) {
    std::cerr << "[REAL_SAVE][CONFIG_ERROR] env=" << config.errorEnvName
              << " value=" << config.errorRawValue
              << " reason=" << config.errorMessage << std::endl;
}

inline void logRealSaveEvent(std::ostream& stream,
                             const char* statusTag,
                             const char* caseId,
                             const RealSaveConfig& config,
                             const ResolvedRealSave& resolved,
                             const char* reason = nullptr) {
    stream << "[REAL_SAVE][" << statusTag << "] case=" << caseId
           << " sample=" << resolved.sampleKey
           << " mode=" << realSaveModeName(config.mode)
           << " source=" << realSaveSourceName(resolved.source)
           << " exists=" << (resolved.exists ? "true" : "false")
           << " path=" << resolved.pathUtf8;
    if (reason != nullptr && reason[0] != '\0') {
        stream << " reason=" << reason;
    }
    stream << std::endl;
}

inline int preflightRealSaveSuite(const char* suiteName,
                                  std::initializer_list<RealSaveSample> suiteSamples,
                                  RealSaveConfig& outConfig) {
    outConfig = loadRealSaveConfig();
    if (!outConfig.valid) {
        logRealSaveConfigError(outConfig);
        return kRealSaveConfigErrorExitCode;
    }

    if (outConfig.mode == RealSaveMode::Required) {
        bool missingAnyRequired = false;
        const std::string preflightCaseId = std::string(suiteName) + ".preflight";
        for (const RealSaveSample sample : suiteSamples) {
            const ResolvedRealSave resolved = resolveRealSave(outConfig, sample);
            if (!resolved.exists) {
                logRealSaveEvent(std::cerr, "BLOCKED", preflightCaseId.c_str(), outConfig,
                                 resolved, "missing_sample_in_required_mode");
                missingAnyRequired = true;
            }
        }
        if (missingAnyRequired) {
            return kRealSaveBlockedExitCode;
        }
    }

    return 0;
}

inline RealSaveBranchDecision beginRealSaveBranch(const char* caseId,
                                                  const RealSaveConfig& config,
                                                  RealSaveSample sample,
                                                  bool requiredInDefaultMode,
                                                  RealSaveRunSummary& summary,
                                                  ResolvedRealSave& outResolved) {
    outResolved = resolveRealSave(config, sample);
    if (outResolved.exists) {
        logRealSaveEvent(std::cout, "RUN", caseId, config, outResolved);
        return RealSaveBranchDecision::Run;
    }

    if (config.mode == RealSaveMode::Required) {
        logRealSaveEvent(std::cerr, "BLOCKED", caseId, config, outResolved,
                         "missing_sample_in_required_mode");
        ++summary.blockedCount;
        return RealSaveBranchDecision::Blocked;
    }

    if (config.mode == RealSaveMode::Default && requiredInDefaultMode) {
        logRealSaveEvent(std::cerr, "BLOCKED", caseId, config, outResolved,
                         "missing_default_required_sample");
        ++summary.blockedCount;
        return RealSaveBranchDecision::Blocked;
    }

    const char* skipReason = (config.mode == RealSaveMode::Optional)
                                 ? "missing_sample_in_optional_mode"
                                 : "missing_optional_sample_in_default_mode";
    logRealSaveEvent(std::cout, "SKIP", caseId, config, outResolved, skipReason);
    ++summary.skippedCount;
    return RealSaveBranchDecision::Skip;
}

inline void finishRealSaveBranchPass(const char* caseId,
                                     const RealSaveConfig& config,
                                     const ResolvedRealSave& resolved,
                                     RealSaveRunSummary& summary) {
    logRealSaveEvent(std::cout, "PASS", caseId, config, resolved);
    ++summary.passedCount;
}

}  // namespace topodia::test_support
