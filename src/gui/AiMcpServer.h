#pragma once

#include "app/AiBridgeService.h"
#include <QObject>
#include <QString>
#include <QList>

class QTcpServer;
class QTcpSocket;

namespace topodia::gui {
class QtSessionBridge;

struct AiServerConfig {
    quint16 port = 17890;
    bool requireAuth = true;
    QString authToken;
    bool allowWriteProposals = false;
    bool allowDangerousOperations = false;
    bool enabled = false;
    static AiServerConfig fromSettings();
    void save() const;
};

struct AiCallLog {
    QString time, method;
    int status;
    qint64 elapsedMs;
    QString summary;
};

class AiMcpServer : public QObject {
    Q_OBJECT
public:
    explicit AiMcpServer(QtSessionBridge* bridge, QObject* parent = nullptr);
    ~AiMcpServer() override;
    void recordGuiDiagnostic(const QString& category, const QString& title, const QString& message);
    bool start(AiServerConfig config, QString* error = nullptr);
    bool restoreAutoStartIfEnabled(QString* errorOut = nullptr);
    void stop();
    void applyPermissionConfig(bool allowWriteProposals, bool allowDangerousOperations);
    bool isListening() const;
    quint16 serverPort() const;
    QString serverAddress() const;
    const AiServerConfig& config() const { return config_; }
    uint64_t documentRevision() const { return revision_; }
    app::AiBridgeAccessPolicy policy() const;
    app::AiBridgeService& service() { return service_; }
    bool mergingProposals() const { return mergingProposals_; }
    core::OperationResult<void> executeProposalMerge(std::unique_ptr<app::MacroCommand> command,
                                                     std::string proposalId);
    const QList<AiCallLog>& logs() const { return logs_; }
    void clearLogs();
    QString buildAutoInstallPrompt() const;
    static QString autoInstallPrompt(const AiServerConfig& config, bool isSupportEdition);
    QString buildClientConfigSnippet(const QString& clientKind) const;
    static QString clientConfigSnippet(const QString& kind, const AiServerConfig& config);
    QString compactContext() const;
signals:
    void logAppended();
    void proposalsChanged();
    void listeningChanged();
private:
    bool eventFilter(QObject* obj, QEvent* event) override;
    void acceptClient(QTcpSocket* socket);
    QtSessionBridge* bridge_;
    QTcpServer* listener_;
    AiServerConfig config_;
    app::AiBridgeService service_;
    QList<AiCallLog> logs_;
    uint64_t revision_ = 0;
    bool mergingProposals_ = false;
};
}  // namespace topodia::gui
