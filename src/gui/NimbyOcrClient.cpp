#include "gui/NimbyOcrClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>

namespace railweave::gui {

namespace {

bool hasNimbyScript(const QString& dirPath) {
    if (dirPath.trimmed().isEmpty()) {
        return false;
    }
    return QFileInfo::exists(QDir(dirPath).filePath(QStringLiteral("nimby_ocr.py")));
}

bool hasModelWeights(const QString& dirPath) {
    if (dirPath.trimmed().isEmpty()) {
        return false;
    }
    const QDir d(dirPath);
    return QFileInfo::exists(d.filePath(QStringLiteral("det"))) ||
           QFileInfo::exists(d.filePath(QStringLiteral("rec")));
}

QStringList parseLinesFromText(const QString& text) {
    QStringList out;
    const QStringList rawLines = text.split(QLatin1Char('\n'));
    for (const QString& ln : rawLines) {
        if (!ln.trimmed().isEmpty()) {
            out.append(ln);
        }
    }
    return out;
}

}  // namespace

NimbyOcrProcessClient::NimbyOcrProcessClient(QObject* parent) : QObject(parent) {}

NimbyOcrProcessClient::~NimbyOcrProcessClient() {
    stopProcess();
}

QString NimbyOcrProcessClient::findOcrRoot() {
    QStringList candidates;

    QSettings qs(QStringLiteral("NetDia"), QStringLiteral("NetDia"));
    QString settingsPath = qs.value(QStringLiteral("ocr/homePath")).toString().trimmed();
    if (settingsPath.isEmpty()) {
        const QSettings legacyQs(QStringLiteral("RailWeave"), QStringLiteral("RailWeave"));
        settingsPath = legacyQs.value(QStringLiteral("ocr/homePath")).toString().trimmed();
    }
    if (!settingsPath.isEmpty()) {
        candidates.append(settingsPath);
    }

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates.append(QDir::cleanPath(appDir + QStringLiteral("/../src/ocr")));
        candidates.append(QDir::cleanPath(appDir + QStringLiteral("/../../src/ocr")));
    }

    const QString cwd = QDir::currentPath();
    if (!cwd.isEmpty()) {
        candidates.append(QDir::cleanPath(cwd + QStringLiteral("/src/ocr")));
    }

    const QString envHome = qEnvironmentVariable("NIMBY_OCR_HOME").trimmed();
    if (!envHome.isEmpty()) {
        candidates.append(envHome);
    }

    candidates.append(QStringLiteral("D:/CODE/DSH/OCR"));

    for (const QString& dir : candidates) {
        if (hasNimbyScript(dir)) {
            return QDir::cleanPath(dir);
        }
    }
    return {};
}

QString NimbyOcrProcessClient::findPythonExecutable(const QString& ocrRoot, bool preferGpu) {
    QStringList pyCandidates;
    if (!ocrRoot.isEmpty()) {
        const QDir rootDir(ocrRoot);
        const QString gpuPy = rootDir.filePath(QStringLiteral(".venv-gpu/Scripts/python.exe"));
        const QString cpuPy = rootDir.filePath(QStringLiteral(".venv/Scripts/python.exe"));
        const QString parentGpuPy =
            QDir::cleanPath(ocrRoot + QStringLiteral("/../.venv-gpu/Scripts/python.exe"));
        const QString parentCpuPy =
            QDir::cleanPath(ocrRoot + QStringLiteral("/../.venv/Scripts/python.exe"));

        if (preferGpu) {
            pyCandidates << gpuPy << parentGpuPy << cpuPy << parentCpuPy;
        } else {
            pyCandidates << cpuPy << parentCpuPy << gpuPy << parentGpuPy;
        }
    }

    for (const QString& cand : pyCandidates) {
        if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
            return cand;
        }
    }

    const QString sysPy = QStandardPaths::findExecutable(QStringLiteral("python"));
    if (!sysPy.isEmpty()) {
        return sysPy;
    }
    return QStandardPaths::findExecutable(QStringLiteral("python3"));
}

QString NimbyOcrProcessClient::findModelsDir(const QString& ocrRoot) {
    const QString envModels = qEnvironmentVariable("NIMBY_OCR_MODELS").trimmed();
    if (hasModelWeights(envModels)) {
        return QDir::cleanPath(envModels);
    }
    if (!ocrRoot.isEmpty()) {
        const QString localModels = QDir(ocrRoot).filePath(QStringLiteral("models"));
        if (hasModelWeights(localModels)) {
            return QDir::cleanPath(localModels);
        }
        const QString siblingModels =
            QDir::cleanPath(ocrRoot + QStringLiteral("/../NimbyRailsOcr/models"));
        if (hasModelWeights(siblingModels)) {
            return siblingModels;
        }
    }
    const QString fallbackModels = QStringLiteral("D:/CODE/DSH/NimbyRailsOcr/models");
    if (hasModelWeights(fallbackModels)) {
        return fallbackModels;
    }
    return {};
}

bool NimbyOcrProcessClient::isEnvironmentAvailable() const {
    const QString root = findOcrRoot();
    if (root.isEmpty()) {
        return false;
    }
    return !findPythonExecutable(root, false).isEmpty();
}

bool NimbyOcrProcessClient::isBusy() const {
    return !queuedRequests_.empty() || !inflightRequests_.empty() ||
           (windowCaptureProcess_ != nullptr &&
            windowCaptureProcess_->state() != QProcess::NotRunning);
}

QString NimbyOcrProcessClient::nextRequestId() {
    ++requestSeq_;
    return QStringLiteral("ocr_%1").arg(requestSeq_);
}

void NimbyOcrProcessClient::stopProcess() {
    ready_ = false;
    stdoutBuffer_.clear();

    if (serveProcess_) {
        disconnect(serveProcess_, nullptr, this, nullptr);
        if (serveProcess_->state() != QProcess::NotRunning) {
            serveProcess_->closeWriteChannel();
            serveProcess_->terminate();
            if (!serveProcess_->waitForFinished(400)) {
                serveProcess_->kill();
                serveProcess_->waitForFinished(400);
            }
        }
        serveProcess_->deleteLater();
        serveProcess_ = nullptr;
    }

    if (windowCaptureProcess_) {
        disconnect(windowCaptureProcess_, nullptr, this, nullptr);
        if (windowCaptureProcess_->state() != QProcess::NotRunning) {
            windowCaptureProcess_->terminate();
            if (!windowCaptureProcess_->waitForFinished(400)) {
                windowCaptureProcess_->kill();
                windowCaptureProcess_->waitForFinished(400);
            }
        }
        windowCaptureProcess_->deleteLater();
        windowCaptureProcess_ = nullptr;
    }

    queuedRequests_.clear();
    inflightRequests_.clear();
    activeWindowRequestId_.clear();
}

bool NimbyOcrProcessClient::ensureServeProcess(bool useGpu, QString* errorOut) {
    const QString ocrRoot = findOcrRoot();
    if (ocrRoot.isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral(
                "未找到 nimby_ocr.py（请检查设置中的 OCR 路径或 src/ocr 目录）。");
        }
        return false;
    }

    const QString pythonExe = findPythonExecutable(ocrRoot, useGpu);
    if (pythonExe.isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral(
                "未找到可用的 Python 解释器（.venv-gpu / .venv / 系统 python）。");
        }
        return false;
    }

    if (serveProcess_ && serveProcess_->state() != QProcess::NotRunning &&
        currentUseGpu_ == useGpu) {
        return true;
    }

    // Device changed or old process dead: restart cleanly
    if (serveProcess_) {
        disconnect(serveProcess_, nullptr, this, nullptr);
        if (serveProcess_->state() != QProcess::NotRunning) {
            serveProcess_->closeWriteChannel();
            serveProcess_->terminate();
            if (!serveProcess_->waitForFinished(300)) {
                serveProcess_->kill();
                serveProcess_->waitForFinished(300);
            }
        }
        serveProcess_->deleteLater();
        serveProcess_ = nullptr;
    }

    ready_ = false;
    stdoutBuffer_.clear();
    currentUseGpu_ = useGpu;

    serveProcess_ = new QProcess(this);
    serveProcess_->setWorkingDirectory(ocrRoot);

    connect(serveProcess_, &QProcess::readyReadStandardOutput,
            this, &NimbyOcrProcessClient::onServeReadyReadStdout);
    connect(serveProcess_, &QProcess::readyReadStandardError,
            this, &NimbyOcrProcessClient::onServeReadyReadStderr);
    connect(serveProcess_,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &NimbyOcrProcessClient::onServeFinished);
    connect(serveProcess_, &QProcess::errorOccurred,
            this, &NimbyOcrProcessClient::onServeErrorOccurred);

    const QString scriptPath = QDir(ocrRoot).filePath(QStringLiteral("nimby_ocr.py"));
    const QString modelsDir = findModelsDir(ocrRoot);
    const QString deviceStr = useGpu ? QStringLiteral("gpu:0") : QStringLiteral("cpu");

    QStringList args;
    args << scriptPath << QStringLiteral("--serve");
    if (!modelsDir.isEmpty()) {
        args << QStringLiteral("--models") << modelsDir;
    }
    args << QStringLiteral("--device") << deviceStr
         << QStringLiteral("--repeat") << QStringLiteral("3");

    emit statusChanged(QStringLiteral("正在启动 OCR 服务 (%1)...").arg(deviceStr));
    serveProcess_->start(pythonExe, args);
    if (!serveProcess_->waitForStarted(3000)) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法启动 OCR 进程: %1").arg(serveProcess_->errorString());
        }
        serveProcess_->deleteLater();
        serveProcess_ = nullptr;
        return false;
    }
    return true;
}

QString NimbyOcrProcessClient::recognizeImageFile(const QString& imagePath, bool useGpu) {
    const QString reqId = nextRequestId();
    if (imagePath.trimmed().isEmpty() || !QFileInfo::exists(imagePath)) {
        const QString err = QStringLiteral("截图文件不存在: %1").arg(imagePath);
        emit statusChanged(err);
        emit ocrFailed(reqId, err);
        return reqId;
    }

    QString errMsg;
    if (!ensureServeProcess(useGpu, &errMsg)) {
        emit statusChanged(errMsg);
        emit ocrFailed(reqId, errMsg);
        return reqId;
    }

    queuedRequests_.push_back(PendingRequest{reqId, QDir::toNativeSeparators(imagePath)});
    if (ready_) {
        sendQueuedRequests();
    } else {
        emit statusChanged(QStringLiteral("OCR 模型加载中，已加入识别队列..."));
    }
    return reqId;
}

QString NimbyOcrProcessClient::captureNimbyWindowAndRecognize(const QString& titleSubstr,
                                                              bool useGpu) {
    const QString reqId = nextRequestId();
    if (windowCaptureProcess_ && windowCaptureProcess_->state() != QProcess::NotRunning) {
        const QString err = QStringLiteral("窗口截屏识别正在进行中，请稍候。");
        emit statusChanged(err);
        emit ocrFailed(reqId, err);
        return reqId;
    }

    const QString ocrRoot = findOcrRoot();
    if (ocrRoot.isEmpty()) {
        const QString err = QStringLiteral(
            "未找到 nimby_ocr.py（请检查设置中的 OCR 路径或 src/ocr 目录）。");
        emit statusChanged(err);
        emit ocrFailed(reqId, err);
        return reqId;
    }

    const QString pythonExe = findPythonExecutable(ocrRoot, useGpu);
    if (pythonExe.isEmpty()) {
        const QString err = QStringLiteral("未找到可用的 Python 解释器，无法截取 NIMBY 窗口。");
        emit statusChanged(err);
        emit ocrFailed(reqId, err);
        return reqId;
    }

    if (windowCaptureProcess_) {
        windowCaptureProcess_->deleteLater();
        windowCaptureProcess_ = nullptr;
    }

    activeWindowRequestId_ = reqId;
    windowStdout_.clear();
    windowStderr_.clear();

    windowCaptureProcess_ = new QProcess(this);
    windowCaptureProcess_->setWorkingDirectory(ocrRoot);

    connect(windowCaptureProcess_, &QProcess::readyReadStandardOutput, this, [this]() {
        if (windowCaptureProcess_) {
            windowStdout_.append(windowCaptureProcess_->readAllStandardOutput());
        }
    });
    connect(windowCaptureProcess_, &QProcess::readyReadStandardError, this, [this]() {
        if (windowCaptureProcess_) {
            windowStderr_.append(windowCaptureProcess_->readAllStandardError());
        }
    });
    connect(windowCaptureProcess_,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this,
            [this](int exitCode, QProcess::ExitStatus exitStatus) {
                const QString finishedReqId = activeWindowRequestId_;
                activeWindowRequestId_.clear();
                const QString outText = QString::fromUtf8(windowStdout_);
                const QString errText = QString::fromUtf8(windowStderr_).trimmed();
                if (windowCaptureProcess_) {
                    windowCaptureProcess_->deleteLater();
                    windowCaptureProcess_ = nullptr;
                }
                if (exitStatus != QProcess::NormalExit || exitCode != 0) {
                    const QString msg = errText.isEmpty()
                                            ? QStringLiteral("窗口截屏 OCR 失败 (退出码 %1)").arg(exitCode)
                                            : errText;
                    emit statusChanged(msg);
                    emit ocrFailed(finishedReqId, msg);
                    return;
                }
                const QStringList lines = parseLinesFromText(outText);
                emit statusChanged(QStringLiteral("窗口截屏 OCR 完成，共 %1 行").arg(lines.size()));
                emit ocrCompleted(finishedReqId, outText, lines);
            });
    connect(windowCaptureProcess_, &QProcess::errorOccurred,
            this,
            [this](QProcess::ProcessError procErr) {
                if (procErr == QProcess::FailedToStart) {
                    const QString finishedReqId = activeWindowRequestId_;
                    activeWindowRequestId_.clear();
                    const QString msg = QStringLiteral("启动窗口截屏 OCR 进程失败。");
                    if (windowCaptureProcess_) {
                        windowCaptureProcess_->deleteLater();
                        windowCaptureProcess_ = nullptr;
                    }
                    emit statusChanged(msg);
                    emit ocrFailed(finishedReqId, msg);
                }
            });

    const QString scriptPath = QDir(ocrRoot).filePath(QStringLiteral("nimby_ocr.py"));
    const QString modelsDir = findModelsDir(ocrRoot);
    const QString deviceStr = useGpu ? QStringLiteral("gpu:0") : QStringLiteral("cpu");

    QStringList args;
    args << scriptPath << QStringLiteral("--window")
         << (titleSubstr.trimmed().isEmpty() ? QStringLiteral("NIMBY Rails") : titleSubstr.trimmed());
    if (!modelsDir.isEmpty()) {
        args << QStringLiteral("--models") << modelsDir;
    }
    args << QStringLiteral("--device") << deviceStr
         << QStringLiteral("--repeat") << QStringLiteral("3");

    emit statusChanged(QStringLiteral("正在截取窗口“%1”并识别...").arg(titleSubstr));
    windowCaptureProcess_->start(pythonExe, args);
    return reqId;
}

void NimbyOcrProcessClient::sendQueuedRequests() {
    if (!serveProcess_ || !ready_ || serveProcess_->state() != QProcess::Running) {
        return;
    }
    while (!queuedRequests_.empty()) {
        PendingRequest req = std::move(queuedRequests_.front());
        queuedRequests_.pop_front();

        QJsonObject payload;
        payload.insert(QStringLiteral("id"), req.id);
        payload.insert(QStringLiteral("image"), req.imagePath);
        payload.insert(QStringLiteral("repeat"), 3);

        const QByteArray line =
            QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n';
        serveProcess_->write(line);
        inflightRequests_.push_back(std::move(req));
        emit statusChanged(QStringLiteral("正在识别截图 (%1)...").arg(inflightRequests_.back().id));
    }
}

void NimbyOcrProcessClient::onServeReadyReadStdout() {
    if (!serveProcess_) {
        return;
    }
    stdoutBuffer_.append(serveProcess_->readAllStandardOutput());
    while (true) {
        const int nlIdx = stdoutBuffer_.indexOf('\n');
        if (nlIdx < 0) {
            break;
        }
        const QByteArray lineBytes = stdoutBuffer_.left(nlIdx).trimmed();
        stdoutBuffer_.remove(0, nlIdx + 1);
        if (!lineBytes.isEmpty()) {
            handleServeJsonLine(lineBytes);
        }
    }
}

void NimbyOcrProcessClient::onServeReadyReadStderr() {
    if (!serveProcess_) {
        return;
    }
    const QString errChunk = QString::fromUtf8(serveProcess_->readAllStandardError()).trimmed();
    if (!errChunk.isEmpty() && !ready_) {
        const QString lastLine = errChunk.split(QLatin1Char('\n')).last().trimmed();
        if (!lastLine.isEmpty()) {
            emit statusChanged(lastLine);
        }
    }
}

void NimbyOcrProcessClient::handleServeJsonLine(const QByteArray& lineBytes) {
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(lineBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }
    const QJsonObject obj = doc.object();
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("ready")) {
        ready_ = true;
        const QString dev = obj.value(QStringLiteral("device")).toString();
        emit statusChanged(QStringLiteral("OCR 服务已就绪 (%1)").arg(dev));
        sendQueuedRequests();
        return;
    }
    if (type == QStringLiteral("error") && !obj.contains(QStringLiteral("id"))) {
        const QString errMsg = obj.value(QStringLiteral("error")).toString(
            QStringLiteral("OCR 服务启动失败"));
        ready_ = false;
        emit statusChanged(errMsg);
        failAllServeRequests(errMsg);
        return;
    }

    if (obj.contains(QStringLiteral("id"))) {
        const QString reqId = obj.value(QStringLiteral("id")).toString();
        for (auto it = inflightRequests_.begin(); it != inflightRequests_.end(); ++it) {
            if (it->id == reqId) {
                inflightRequests_.erase(it);
                break;
            }
        }
        const bool ok = obj.value(QStringLiteral("ok")).toBool(false);
        if (ok) {
            const QString text = obj.value(QStringLiteral("text")).toString();
            QStringList lines;
            const QJsonArray lineArr = obj.value(QStringLiteral("lines")).toArray();
            for (const QJsonValue& val : lineArr) {
                if (val.isObject()) {
                    const QString t = val.toObject().value(QStringLiteral("text")).toString();
                    if (!t.isEmpty()) {
                        lines.append(t);
                    }
                }
            }
            if (lines.isEmpty()) {
                lines = parseLinesFromText(text);
            }
            emit statusChanged(
                QStringLiteral("识别完成 (%1)，共 %2 行").arg(reqId).arg(lines.size()));
            emit ocrCompleted(reqId, text, lines);
        } else {
            const QString errMsg =
                obj.value(QStringLiteral("error")).toString(QStringLiteral("OCR 识别失败"));
            emit statusChanged(errMsg);
            emit ocrFailed(reqId, errMsg);
        }
    }
}

void NimbyOcrProcessClient::onServeFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    ready_ = false;
    const QString msg = QStringLiteral("OCR 常驻进程已退出 (退出码 %1, 状态 %2)")
                            .arg(exitCode)
                            .arg(static_cast<int>(exitStatus));
    if (!queuedRequests_.empty() || !inflightRequests_.empty()) {
        failAllServeRequests(msg);
    }
    emit statusChanged(msg);
}

void NimbyOcrProcessClient::onServeErrorOccurred(QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart || error == QProcess::Crashed) {
        ready_ = false;
        const QString msg = serveProcess_
                                ? QStringLiteral("OCR 进程异常: %1").arg(serveProcess_->errorString())
                                : QStringLiteral("OCR 进程异常");
        emit statusChanged(msg);
        failAllServeRequests(msg);
    }
}

void NimbyOcrProcessClient::failAllServeRequests(const QString& error) {
    std::deque<PendingRequest> all;
    while (!inflightRequests_.empty()) {
        all.push_back(std::move(inflightRequests_.front()));
        inflightRequests_.pop_front();
    }
    while (!queuedRequests_.empty()) {
        all.push_back(std::move(queuedRequests_.front()));
        queuedRequests_.pop_front();
    }
    for (const auto& req : all) {
        emit ocrFailed(req.id, error);
    }
}

}  // namespace railweave::gui
