#include "support/gui/NimbySaveWatcher.h"

#include "gui/QtSessionBridge.h"
#include "import/NimbyZstdCodec.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <algorithm>

namespace railweave::gui {

NimbySaveWatcher::NimbySaveWatcher(QObject* parent) : QObject(parent) {
    qRegisterMetaType<std::shared_ptr<railweave::import::NimbySaveParseResult>>(
        "std::shared_ptr<railweave::import::NimbySaveParseResult>");

    debounceTimer_.setSingleShot(true);
    connect(&fsWatcher_, &QFileSystemWatcher::directoryChanged, this,
            &NimbySaveWatcher::onDirectoryChanged);
    connect(&debounceTimer_, &QTimer::timeout, this, &NimbySaveWatcher::onDebounceTimeout);
}

NimbySaveWatcher::~NimbySaveWatcher() {
    stopWatching();
}

void NimbySaveWatcher::setTarget(const QString& savePath,
                                 const QString& knownFingerprint,
                                 bool enabled) {
    const QString trimmedPath = savePath.trimmed();
    if (!enabled || trimmedPath.isEmpty()) {
        stopWatching();
        return;
    }

    const QFileInfo fi(trimmedPath);
    const QString absDir = fi.absolutePath();
    const QString fileName = fi.fileName();
    if (absDir.isEmpty() || fileName.isEmpty()) {
        stopWatching();
        return;
    }

    if (watching_ && targetSavePath_ == trimmedPath && watchedDir_ == absDir) {
        updateKnownFingerprint(knownFingerprint);
        return;
    }

    stopWatching();

    targetSavePath_ = trimmedPath;
    watchedDir_ = absDir;
    targetFileName_ = fileName;
    lastKnownFingerprint_ = knownFingerprint;
    lastDispatchedFingerprint_.clear();
    watching_ = true;

    if (QDir(watchedDir_).exists()) {
        fsWatcher_.addPath(watchedDir_);
    }
}

void NimbySaveWatcher::stopWatching() {
    watching_ = false;
    debounceTimer_.stop();
    ++generation_;
    recheckPending_ = false;

    if (cancelToken_) {
        cancelToken_->store(true);
    }
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    workerRunning_.store(false);
    cancelToken_.reset();

    const QStringList dirs = fsWatcher_.directories();
    if (!dirs.isEmpty()) {
        fsWatcher_.removePaths(dirs);
    }
    const QStringList files = fsWatcher_.files();
    if (!files.isEmpty()) {
        fsWatcher_.removePaths(files);
    }

    targetSavePath_.clear();
    watchedDir_.clear();
    targetFileName_.clear();
    lastKnownFingerprint_.clear();
    lastDispatchedFingerprint_.clear();
}

void NimbySaveWatcher::updateKnownFingerprint(const QString& fingerprint) {
    lastKnownFingerprint_ = fingerprint;
    if (!fingerprint.isEmpty() && lastDispatchedFingerprint_ == fingerprint) {
        lastDispatchedFingerprint_.clear();
    }
}

void NimbySaveWatcher::setDebounceMs(int ms) {
    debounceMs_ = std::max(0, ms);
}

void NimbySaveWatcher::triggerCheckNow() {
    if (!watching_ || targetSavePath_.isEmpty()) return;
    debounceTimer_.stop();
    lastDispatchedFingerprint_.clear();
    onDebounceTimeout();
}

void NimbySaveWatcher::onDirectoryChanged(const QString& dirPath) {
    if (!watching_ || targetFileName_.isEmpty()) return;
    if (QDir::cleanPath(dirPath).compare(QDir::cleanPath(watchedDir_), Qt::CaseInsensitive) != 0) {
        return;
    }
    if (resolveTargetFilePathCaseInsensitive().isEmpty()) {
        return;
    }
    debounceTimer_.start(debounceMs_);
}

QString NimbySaveWatcher::resolveTargetFilePathCaseInsensitive() const {
    if (watchedDir_.isEmpty() || targetFileName_.isEmpty()) {
        return {};
    }
    const QFileInfo directInfo(targetSavePath_);
    if (directInfo.exists() && directInfo.isFile()) {
        return directInfo.absoluteFilePath();
    }
    const QDir dir(watchedDir_);
    if (!dir.exists()) {
        return {};
    }
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::Readable);
    for (const QFileInfo& entry : entries) {
        if (entry.fileName().compare(targetFileName_, Qt::CaseInsensitive) == 0) {
            return entry.absoluteFilePath();
        }
    }
    return {};
}

void NimbySaveWatcher::joinFinishedWorkerIfPossible() {
    if (!workerRunning_.load() && workerThread_.joinable()) {
        workerThread_.join();
    }
}

void NimbySaveWatcher::onDebounceTimeout() {
    if (!watching_ || targetSavePath_.isEmpty()) return;

    const QString resolvedPath = resolveTargetFilePathCaseInsensitive();
    if (resolvedPath.isEmpty()) return;

    const QFileInfo fi(resolvedPath);
    if (!fi.exists() || !fi.isFile() || !fi.isReadable() || fi.size() <= 0) {
        return;
    }

    std::string fpStd;
    std::string fpErr;
    const std::string utf8Path = QtSessionBridge::fromQString(resolvedPath);
    if (!import::computeSaveFileFingerprint(utf8Path, fpStd, fpErr) || fpStd.empty()) {
        return;
    }

    const QString fpQ = QtSessionBridge::toQString(fpStd);
    if (fpQ == lastKnownFingerprint_ || fpQ == lastDispatchedFingerprint_) {
        return;
    }

    if (workerRunning_.load()) {
        recheckPending_ = true;
        return;
    }

    joinFinishedWorkerIfPossible();
    startBackgroundParse(resolvedPath, fpQ);
}

void NimbySaveWatcher::startBackgroundParse(const QString& resolvedPath,
                                            const QString& fingerprint) {
    lastDispatchedFingerprint_ = fingerprint;
    const std::uint64_t gen = ++generation_;
    auto token = std::make_shared<std::atomic<bool>>(false);
    cancelToken_ = token;
    workerRunning_.store(true);

    const std::string utf8Path = QtSessionBridge::fromQString(resolvedPath);
    const QString emitSavePath = targetSavePath_;

    workerThread_ = std::thread([this, gen, token, utf8Path, emitSavePath, fingerprint]() {
        std::shared_ptr<import::NimbySaveParseResult> parsedPtr;
        if (!token->load()) {
            auto res = import::NimbySaveStationImporter::parseSaveFile(utf8Path);
            if (!token->load() && res.success) {
                parsedPtr = std::make_shared<import::NimbySaveParseResult>(std::move(res.value));
            }
        }
        workerRunning_.store(false);
        if (token->load()) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, gen, token, emitSavePath, fingerprint, parsedPtr]() {
                if (token->load() || gen != generation_ || !watching_) {
                    return;
                }
                joinFinishedWorkerIfPossible();
                if (parsedPtr) {
                    emit saveChangedOnDisk(emitSavePath, fingerprint, parsedPtr);
                } else if (lastDispatchedFingerprint_ == fingerprint) {
                    lastDispatchedFingerprint_.clear();
                }
                if (recheckPending_) {
                    recheckPending_ = false;
                    onDebounceTimeout();
                }
            },
            Qt::QueuedConnection);
    });
}

}  // namespace railweave::gui
