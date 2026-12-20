#pragma once

#include "import/NimbySaveStationImporter.h"

#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QTimer>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

namespace railweave::gui {

/// 后台监听已绑定 .nimbyrails5 存档所在父目录，防抖并异步只读解析变更的服务。
class NimbySaveWatcher : public QObject {
    Q_OBJECT

public:
    explicit NimbySaveWatcher(QObject* parent = nullptr);
    ~NimbySaveWatcher() override;

    /// 配置监听目标路径、已知最新指纹与启停状态；enabled=false 或路径为空时停止监听。
    void setTarget(const QString& savePath, const QString& knownFingerprint, bool enabled);

    /// 立即停止监听并取消/安全回收后台解析线程。
    void stopWatching();

    /// 同步成功后更新已知最新指纹，避免对同一版本重复提示。
    void updateKnownFingerprint(const QString& fingerprint);

    bool isWatching() const { return watching_; }
    QString watchedSavePath() const { return targetSavePath_; }

    /// 设置目录事件防抖间隔（默认 1500ms，测试可调短如 100ms）。
    void setDebounceMs(int ms);
    int debounceMs() const { return debounceMs_; }

    /// 立即触发一次文件指纹与增量解析检查（便于手动刷新或自动化测试）。
    void triggerCheckNow();

signals:
    void saveChangedOnDisk(const QString& savePath,
                           const QString& fingerprint,
                           std::shared_ptr<railweave::import::NimbySaveParseResult> parsed);

private slots:
    void onDirectoryChanged(const QString& dirPath);
    void onDebounceTimeout();

private:
    QString resolveTargetFilePathCaseInsensitive() const;
    void startBackgroundParse(const QString& resolvedPath, const QString& fingerprint);
    void joinFinishedWorkerIfPossible();

    QFileSystemWatcher fsWatcher_;
    QTimer debounceTimer_;
    int debounceMs_ = 1500;

    bool watching_ = false;
    QString targetSavePath_;
    QString watchedDir_;
    QString targetFileName_;
    QString lastKnownFingerprint_;
    QString lastDispatchedFingerprint_;

    std::uint64_t generation_ = 0;
    std::shared_ptr<std::atomic<bool>> cancelToken_;
    std::atomic<bool> workerRunning_{false};
    bool recheckPending_ = false;
    std::thread workerThread_;
};

}  // namespace railweave::gui
