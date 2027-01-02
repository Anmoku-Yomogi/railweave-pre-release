#include "support/gui/NimbySaveWatcher.h"

#include "gui/QtSessionBridge.h"
#include "import/NimbyZstdCodec.h"

#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <iterator>

namespace topodia::gui {

NimbySaveWatcher::NimbySaveWatcher(QObject* parent) : QObject(parent) {
    qRegisterMetaType<std::shared_ptr<topodia::import::NimbySaveParseResult>>(
        "std::shared_ptr<topodia::import::NimbySaveParseResult>");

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
    retryCount_ = 0;
    runner_.cancel();
    recheckPending_ = false;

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
    retryCount_ = 0;
    lastDispatchedFingerprint_.clear();
    onDebounceTimeout();
}

void NimbySaveWatcher::onDirectoryChanged(const QString& dirPath) {
    if (!watching_ || targetFileName_.isEmpty()) return;
    if (QDir::cleanPath(dirPath).compare(QDir::cleanPath(watchedDir_), Qt::CaseInsensitive) != 0) {
        return;
    }
    retryCount_ = 0;
    debounceTimer_.start(debounceMs_);
}

static QString resolveTargetFilePath(const QString& path) {
    const QFileInfo file(path);
    if (file.isFile()) return file.absoluteFilePath();
    const auto entries = file.dir().entryInfoList(QDir::Files | QDir::Readable);
    for (const auto& entry : entries)
        if (entry.fileName().compare(file.fileName(), Qt::CaseInsensitive) == 0)
            return entry.absoluteFilePath();
    return {};
}

void NimbySaveWatcher::onDebounceTimeout() {
    if (!watching_ || targetSavePath_.isEmpty()) return;
    if (runner_.running()) {
        recheckPending_ = true;
        return;
    }

    struct Result {
        QString fingerprint;
        std::shared_ptr<import::NimbySaveParseResult> parsed;
        bool unchanged = false;
        bool changedAgain = false;
    };
    auto result = std::make_shared<Result>();
    const auto path = targetSavePath_;
    runner_.start([path, result, known = lastKnownFingerprint_, sent = lastDispatchedFingerprint_] {
        const auto resolved = resolveTargetFilePath(path);
        if (resolved.isEmpty()) return;
        const auto utf8 = QtSessionBridge::fromQString(resolved);
        result->fingerprint = QtSessionBridge::toQString(nimbyFingerprint(utf8));
        result->unchanged = result->fingerprint == known || result->fingerprint == sent;
        if (result->unchanged) return;
        import::NimbyImportProgress::checkpoint();
        auto save = import::NimbySaveStationImporter::parseSaveFile(utf8);
        import::NimbyImportProgress::checkpoint();
        result->changedAgain = result->fingerprint != QtSessionBridge::toQString(nimbyFingerprint(utf8));
        if (save.success && !result->changedAgain)
            result->parsed = std::make_shared<import::NimbySaveParseResult>(std::move(save.value));
    }, [this, path, result](const std::string& error) {
        if (!watching_ || targetSavePath_ != path) return;
        // 检查期间的新目录事件已安排下一次防抖，旧结果不能覆盖它。
        if (debounceTimer_.isActive()) {
            recheckPending_ = false;
            return;
        }
        if (recheckPending_ || result->changedAgain) {
            recheckPending_ = false;
            retryCount_ = 0;
            debounceTimer_.start(debounceMs_);
            return;
        }
        if (result->unchanged || (!result->fingerprint.isEmpty()
            && (result->fingerprint == lastKnownFingerprint_ || result->fingerprint == lastDispatchedFingerprint_))) {
            retryCount_ = 0;
            return;
        }
        if (!error.empty() || !result->parsed) {
            // 替换间隙或独占写锁解除后可能不再产生目录事件。
            constexpr int delaysMs[] = {500, 1000, 2000, 4000};
            if (retryCount_ < static_cast<int>(std::size(delaysMs)))
                debounceTimer_.start(delaysMs[retryCount_++]);
            return;
        }
        retryCount_ = 0;
        lastDispatchedFingerprint_ = result->fingerprint;
        emit saveChangedOnDisk(path, result->fingerprint, std::move(result->parsed));
    });
}

}  // namespace topodia::gui
