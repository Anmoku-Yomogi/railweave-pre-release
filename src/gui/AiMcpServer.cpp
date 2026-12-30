#include "gui/AiMcpServer.h"

#include "gui/AppSettings.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

namespace topodia::gui {
namespace {
constexpr int maxHeaders = 16 * 1024;
constexpr int maxBody = 4 * 1024 * 1024;

bool localHost(const QByteArray& host, quint16 port) {
    return host == "127.0.0.1" || host == "localhost" ||
           host == "127.0.0.1:" + QByteArray::number(port) || host == "localhost:" + QByteArray::number(port);
}
}  // namespace

AiServerConfig AiServerConfig::fromSettings() {
    auto& settings = AppSettings::instance();
    return {quint16(settings.aiServerPort()),settings.aiServerRequireAuth(),
            settings.aiServerAuthToken(),settings.aiServerAllowWriteProposals(),
            isSupportEditionEnabled() && settings.aiServerAllowWriteProposals() && settings.aiServerAllowDangerousOperations(),
            settings.aiServerEnabled()};
}

void AiServerConfig::save() const {
    auto& settings = AppSettings::instance();
    settings.setAiServerPort(port);
    settings.setAiServerEnabled(enabled);
    settings.setAiServerRequireAuth(requireAuth);
    settings.setAiServerAuthToken(authToken);
    settings.setAiServerAllowWriteProposals(allowWriteProposals);
    settings.setAiServerAllowDangerousOperations(isSupportEditionEnabled() && allowWriteProposals && allowDangerousOperations);
}

AiMcpServer::AiMcpServer(QtSessionBridge* bridge, QObject* parent)
    : QObject(parent), bridge_(bridge), listener_(new QTcpServer(this)), config_(AiServerConfig::fromSettings()) {
    if (auto* extension = activeSupportExtension(); extension && isSupportEditionEnabled())
        service_.setExternalToolProvider(extension->createAiExternalToolProvider());
    connect(listener_, &QTcpServer::newConnection, this, [this] {
        while (auto* socket = listener_->nextPendingConnection()) acceptClient(socket);
    });
    connect(bridge_, &QtSessionBridge::dataChanged, this, [this] {
        ++revision_;
        service_.invalidateQueryCache();
    });
    connect(bridge_, &QtSessionBridge::statusMessage, this, [this](const QString& msg, bool isError) {
        if (isError && !msg.trimmed().isEmpty()) recordGuiDiagnostic("command_error",tr("操作失败"),msg);
    });
    if (auto* app = QCoreApplication::instance()) app->installEventFilter(this);
    connect(bridge_, &QtSessionBridge::projectReplaced, this, [this] {
        ++revision_;
        service_.clearPendingProposals();
        service_.clearDiagnostics();
        emit proposalsChanged();
    });
}

AiMcpServer::~AiMcpServer() {
    if (auto* app = QCoreApplication::instance()) app->removeEventFilter(this);
}

core::OperationResult<void> AiMcpServer::executeProposalMerge(std::unique_ptr<app::MacroCommand> command,
                                                             std::string proposalId) {
    // Keep document notifications and revision changes synchronous. Only the
    // draft overlay waits for the successful removal of the merged proposals.
    {
        QScopedValueRollback<bool> merging(mergingProposals_,true);
        auto result = bridge_->execute(std::move(command),false);
        if (!result.success) return result;
        if (proposalId.empty()) service_.clearPendingProposals();
        else service_.removePendingProposal(proposalId);
        service_.revalidateAllProposals(bridge_->document(),bridge_->activeLayoutId(),policy(),revision_);
    }
    emit proposalsChanged();
    return core::OperationResult<void>::ok();
}

void AiMcpServer::recordGuiDiagnostic(const QString& category, const QString& title, const QString& message) {
    const auto time = QTime::currentTime().toString("HH:mm:ss").toStdString();
    const auto heading = title.left(200).toStdString();
    const auto body = message.left(1000).toStdString();
    const auto& records = service_.diagnostics();
    if (!records.empty()) {
        const auto& last = records.back();
        if (last.time == time && last.category == category.toStdString() &&
            last.title == heading && last.message == body) return;
    }
    service_.recordDiagnostic(time,category.toStdString(),heading,body);
}

bool AiMcpServer::eventFilter(QObject* obj, QEvent* event) {
    if (event->type() != QEvent::Show) return false;
    auto* box = qobject_cast<QMessageBox*>(obj);
    if (!box || (box->icon() != QMessageBox::Warning && box->icon() != QMessageBox::Critical)) return false;
    QStringList parts{box->text(),box->informativeText(),box->detailedText()};
    parts.removeAll(QString());
    recordGuiDiagnostic(box->icon() == QMessageBox::Critical ? "dialog_error" : "dialog_warning",
                        box->windowTitle(),parts.join('\n'));
    return false;
}

bool AiMcpServer::restoreAutoStartIfEnabled(QString* errorOut) {
    if (errorOut) errorOut->clear();
    const auto cfg = AiServerConfig::fromSettings();
    QString error;
    if (!cfg.enabled || start(cfg,&error)) return true;
    recordGuiDiagnostic("server_start_error",tr("本地 AI 服务自动启动失败"),error);
    if (errorOut) *errorOut = error;
    return false;
}

bool AiMcpServer::start(AiServerConfig config, QString* error) {
    config.allowDangerousOperations &= isSupportEditionEnabled() && config.allowWriteProposals;
    if (config.port && config.port < 1024) {
        if (error) *error = tr("端口须为 0 或 1024–65535");
        return false;
    }
    if (config.authToken.trimmed().isEmpty()) config.authToken = AppSettings::generateAiToken();
    if (isListening() && config.port == config_.port) {
        config_ = config;
        emit listeningChanged();
        return true;
    }
    if (isListening()) stop();
    if (!listener_->listen(QHostAddress::LocalHost,config.port)) {
        if (error) *error = listener_->errorString();
        return false;
    }
    config_ = config;
    emit listeningChanged();
    return true;
}

void AiMcpServer::applyPermissionConfig(bool allowWriteProposals, bool allowDangerousOperations) {
    config_.allowWriteProposals = allowWriteProposals;
    config_.allowDangerousOperations = isSupportEditionEnabled() && allowWriteProposals && allowDangerousOperations;
    auto& settings = AppSettings::instance();
    settings.setAiServerAllowWriteProposals(config_.allowWriteProposals);
    settings.setAiServerAllowDangerousOperations(config_.allowDangerousOperations);
    emit listeningChanged();
}

void AiMcpServer::stop() {
    config_.enabled = false;
    listener_->close();
    for (auto* socket : listener_->findChildren<QTcpSocket*>()) socket->abort();
    emit listeningChanged();
}

bool AiMcpServer::isListening() const { return listener_->isListening(); }
quint16 AiMcpServer::serverPort() const { return listener_->serverPort(); }
QString AiMcpServer::serverAddress() const { return listener_->serverAddress().toString(); }

app::AiBridgeAccessPolicy AiMcpServer::policy() const {
    auto& settings = AppSettings::instance();
    return {config_.allowWriteProposals,settings.effectiveConflictLevel(),settings.conflictSafetyHeadwaySeconds(),
            config_.allowWriteProposals && config_.allowDangerousOperations};
}

QString AiMcpServer::compactContext() const {
    const auto p = policy();
    return QString::fromStdString(app::AiBridgeService::exportCompactAiContextText(
        bridge_->document(),p.conflictLevel,p.safetyHeadwaySeconds));
}

QString AiMcpServer::autoInstallPrompt(const AiServerConfig& config, bool isSupportEdition) {
    if (!config.port) return {};
    const QString host = QStringLiteral("http://127.0.0.1:%1").arg(config.port);
    const QString scope = isSupportEdition ? tr("Support 含路网、站场、批量排图与冲突消解") : tr("Free 限单车次");
    const QString permission = config.allowWriteProposals ? tr("允许提交待审修改提案") : tr("仅只读查询");
    const QString auth = config.requireAuth
        ? tr("请求头 Authorization: Bearer %1（等效请求头 X-TopoDia-Token: %1）").arg(config.authToken)
        : tr("无需认证请求头");
    return tr("请将本机正在运行的 TopoDia 铁路路网与运行图软件的 MCP 服务注册为名为 topodia 的外部工具源。\n"
              "协议 MCP (Model Context Protocol) / Streamable HTTP，使用 JSON-RPC 2.0 POST %1/mcp\n"
              "健康检查 GET %1/health\n%2\n"
              "当前权限为%3。版本范围为%4。所有写入工具只生成待审提案，不会直接修改工程，须由我在界面审阅后手动合并。\n"
              "你可在用户审阅前连续调用多个写入提案工具（后续查询与提案会自动叠加在已有待审草稿之上），如需撤回草稿可调用 discard_pending_proposal；当用户提到软件报错或校验异常时，请先调用 get_diagnostics_and_recent_errors 获取最新报错与校验详情再辅助排查修复。\n"
              "请按你当前运行环境的标准 MCP 配置方式注册。支持热重载时请直接生效，如需重启客户端请告知我。"
              "配置完成后请立即调用 get_project_summary(includeConflicts=false) 验证连通性并汇报当前工程概况。"
              "请妥善保管访问令牌，不要公开发布或泄露。").arg(host,auth,permission,scope)
        + (isSupportEdition && config.allowWriteProposals
            ? tr("\n解绑模板车次、批量删车等高危操作需用户在「AI 助手 → 权限设置」中显式开启，当前%1。")
                .arg(config.allowDangerousOperations ? tr("已开启") : tr("未开启")) : QString());
}

QString AiMcpServer::buildAutoInstallPrompt() const {
    auto cfg = isListening() ? config_ : AiServerConfig::fromSettings();
    if (isListening()) cfg.port = serverPort();
    return autoInstallPrompt(cfg,isSupportEditionEnabled());
}

QString AiMcpServer::clientConfigSnippet(const QString& kind, const AiServerConfig& config) {
    const auto url = QStringLiteral("http://127.0.0.1:%1/mcp").arg(config.port);
    if (kind.contains("YAML",Qt::CaseInsensitive)) {
        auto yaml = QStringLiteral("serverName: topodia\ntransport: streamable-http\nurl: %1\n").arg(url);
        if (config.requireAuth) {
            auto token = config.authToken;
            yaml += QStringLiteral("headers:\n  Authorization: 'Bearer %1'\n").arg(token.replace("'","''"));
        }
        return yaml;
    }
    QJsonObject entry;
    if (kind.contains("Antigravity",Qt::CaseInsensitive)) entry["serverUrl"] = url;
    else {
        entry["url"] = url;
        if (!kind.contains("Cursor",Qt::CaseInsensitive) && !kind.contains("Claude",Qt::CaseInsensitive))
            entry["type"] = "http";
    }
    if (config.requireAuth) entry["headers"] = QJsonObject{{"Authorization","Bearer " + config.authToken}};
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"mcpServers",QJsonObject{{"TopoDia",entry}}}}).toJson());
}

QString AiMcpServer::buildClientConfigSnippet(const QString& kind) const {
    auto config = isListening() ? config_ : AiServerConfig::fromSettings();
    if (isListening()) config.port = serverPort();
    return clientConfigSnippet(kind,config);
}

void AiMcpServer::clearLogs() {
    logs_.clear();
    emit logAppended();
}

void AiMcpServer::acceptClient(QTcpSocket* socket) {
    connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
    socket->setReadBufferSize(maxHeaders + maxBody + 1);
    QTimer::singleShot(15000,socket,&QTcpSocket::abort);
    QElapsedTimer elapsed;
    elapsed.start();
    // One bounded request per connection. Leave incomplete packets in Qt's read buffer.
    auto receive = [this,socket,elapsed] {
        using namespace json;
        if (socket->state() != QAbstractSocket::ConnectedState || !isListening()) return;
        QString method = "HTTP";
        auto send = [&](int status, QByteArray reason, const JsonValue& payload, QString summary) {
            const auto body = status == 202 ? QByteArray{} : QByteArray::fromStdString(payload.dump(0));
            socket->write("HTTP/1.1 " + QByteArray::number(status) + " " + reason +
                (status == 202 ? "" : "\r\nContent-Type: application/json; charset=utf-8") +
                "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\n\r\n" + body);
            socket->disconnectFromHost();
            logs_.append({QDateTime::currentDateTime().toString("HH:mm:ss"),method.left(80),
                          status,elapsed.elapsed(),summary.left(120)});
            if (logs_.size() > 100) logs_.removeFirst();
            emit logAppended();
        };
        auto reject = [&](int status, QByteArray reason) {
            send(status,reason,JsonObject{{"error",reason.toStdString()}},QString::fromLatin1(reason));
        };
        auto head = socket->peek(maxHeaders);
        const auto end = head.indexOf("\r\n\r\n");
        if (end < 0) {
            if (head.size() >= maxHeaders) reject(431,"Headers Too Large");
            return;
        }
        auto lines = head.left(end).split('\n');
        auto first = lines.takeFirst().trimmed().split(' ');
        if (first.size() != 3) return reject(400,"Bad Request");
        QHash<QByteArray,QByteArray> headers;
        for (auto line : lines) {
            const auto colon = line.indexOf(':');
            if (colon <= 0) return reject(400,"Bad Request");
            auto key = line.left(colon).trimmed().toLower();
            if (headers.contains(key)) return reject(400,"Duplicate Header");
            headers.insert(key,line.mid(colon+1).trimmed());
        }
        if (headers.contains("host") && !localHost(headers.value("host").toLower(),serverPort()))
            return reject(403,"Forbidden");
        if (headers.contains("origin")) {
            const auto origin = headers.value("origin").toLower();
            if (origin != "http://127.0.0.1:" + QByteArray::number(serverPort()) &&
                origin != "http://localhost:" + QByteArray::number(serverPort())) return reject(403,"Forbidden");
        }
        method = QString::fromLatin1(first[0] + " " + first[1]);
        auto count = [&] { return int64_t(service_.pendingProposals().size()); };
        if (first[0] == "GET" && first[1] == "/health") {
            return send(200,"OK",JsonObject{{"ok",true},{"app","TopoDia"},
                {"mode",config_.allowWriteProposals ? "propose_write" : "read_only"},
                {"pendingProposals",count()}},tr("健康检查"));
        }
        if (first[1] != "/mcp" && first[1] != "/") return reject(404,"Not Found");
        if (first[0] != "POST") return reject(405,"Method Not Allowed");
        const auto token = config_.authToken.toUtf8();
        if (config_.requireAuth && headers.value("authorization") != "Bearer " + token &&
            headers.value("x-topodia-token") != token) return reject(401,"Unauthorized");
        bool ok = false;
        auto size = headers.value("content-length").toLongLong(&ok);
        if (!ok || size < 0 || headers.contains("transfer-encoding")) return reject(400,"Bad Request");
        if (size > maxBody) return reject(413,"Payload Too Large");
        if (socket->bytesAvailable() < end + 4 + size) return;
        socket->read(end+4);
        JsonValue request;
        std::string parseError;
        if (!JsonValue::parse(socket->read(size).toStdString(),request,parseError))
            return send(200,"OK",JsonObject{{"jsonrpc","2.0"},{"id",nullptr},
                {"error",JsonObject{{"code",-32700},{"message","Parse error"}}}},tr("JSON 解析失败"));
        if (auto* m = request.find("method")) method = QString::fromStdString(m->asString());
        auto* params = request.find("params");
        if (method == "tools/call" && params && params->find("name"))
            method = QString::fromStdString(params->find("name")->asString());
        const auto before = count();
        auto reply = service_.handleJsonRpcRequest(request,bridge_->document(),bridge_->activeLayoutId(),policy(),revision_);
        if (reply.isNull()) return send(202,"Accepted",reply,tr("通知已接收"));
        const auto* result = reply.find("result");
        const bool failed = reply.find("error") || (result && result->find("isError") && result->find("isError")->asBool());
        const bool changed = count() != before;
        send(200,"OK",reply,failed ? tr("调用失败") : changed ? tr("待审提案已更新") : tr("成功"));
        if (changed) emit proposalsChanged();
    };
    connect(socket,&QTcpSocket::readyRead,this,receive);
    if (socket->bytesAvailable()) receive();
}
}  // namespace topodia::gui
