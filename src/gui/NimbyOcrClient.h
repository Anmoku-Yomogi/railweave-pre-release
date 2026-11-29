#pragma once

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <deque>

namespace railweave::gui {

/// 封装外部 Python PaddleOCR 服务（nimby_ocr.py --serve / --window）的进程通信客户端。
class NimbyOcrProcessClient : public QObject {
    Q_OBJECT

public:
    explicit NimbyOcrProcessClient(QObject* parent = nullptr);
    ~NimbyOcrProcessClient() override;

    static QString findOcrRoot();
    static QString findPythonExecutable(const QString& ocrRoot, bool preferGpu);
    static QString findModelsDir(const QString& ocrRoot);

    bool isEnvironmentAvailable() const;
    bool isReady() const { return ready_; }
    bool isBusy() const;

    /// 通过常驻 `--serve` 进程异步识别图片文件，返回请求 ID；若环境缺失则触发 ocrFailed。
    QString recognizeImageFile(const QString& imagePath, bool useGpu = true);

    /// 通过 `--window` 子进程截取目标窗口并识别，返回请求 ID；若环境缺失则触发 ocrFailed。
    QString captureNimbyWindowAndRecognize(
        const QString& titleSubstr = QStringLiteral("NIMBY Rails"),
        bool useGpu = true);

    void stopProcess();

signals:
    void ocrCompleted(const QString& requestId, const QString& text, const QStringList& lines);
    void ocrFailed(const QString& requestId, const QString& error);
    void statusChanged(const QString& status);

private slots:
    void onServeReadyReadStdout();
    void onServeReadyReadStderr();
    void onServeFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onServeErrorOccurred(QProcess::ProcessError error);

private:
    struct PendingRequest {
        QString id;
        QString imagePath;
    };

    bool ensureServeProcess(bool useGpu, QString* errorOut);
    void handleServeJsonLine(const QByteArray& lineBytes);
    void sendQueuedRequests();
    void failAllServeRequests(const QString& error);
    QString nextRequestId();

    QProcess* serveProcess_ = nullptr;
    QByteArray stdoutBuffer_;
    bool ready_ = false;
    bool currentUseGpu_ = true;
    int requestSeq_ = 0;

    std::deque<PendingRequest> queuedRequests_;
    std::deque<PendingRequest> inflightRequests_;
    QProcess* windowCaptureProcess_ = nullptr;
    QString activeWindowRequestId_;
    QByteArray windowStdout_;
    QByteArray windowStderr_;
};

}  // namespace railweave::gui
