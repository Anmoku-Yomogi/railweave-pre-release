#include "gui/QtSessionBridge.h"

#include <QStringList>
#include <QScopedValueRollback>

namespace topodia::gui {

QtSessionBridge::QtSessionBridge(QObject* parent) : QObject(parent) {
    session_.setEventCallback([this](const std::vector<core::DataChangedEvent>& events) {
        emit dataChanged(events);
    });
    session_.setResetCallback([this]() {
        if (!switchingActiveLayout_) emit projectReplaced();
        emit documentReset();
        emit activeLayoutChanged(toQString(session_.activeLayoutId()));
    });
    session_.setStateChangedCallback([this]() {
        emit sessionStateChanged();
    });

    // 每 3 分钟自动保存一次恢复快照（仅在已有工程路径且存在未保存改动时）
    recoveryTimer_.setInterval(180 * 1000);
    connect(&recoveryTimer_, &QTimer::timeout, this, &QtSessionBridge::onAutoRecoveryTimeout);
    recoveryTimer_.start();
}

void QtSessionBridge::newProject() {
    session_.newProject();
    emit statusMessage(QStringLiteral("已新建空白铁路工程"), false);
}

core::OperationResult<persistence::LoadResult> QtSessionBridge::loadFromFile(const QString& filePath) {
    auto res = session_.loadFromFile(fromQString(filePath));
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else {
        emit statusMessage(QStringLiteral("已打开工程: ") + filePath, false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::save() {
    auto res = session_.save();
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else {
        emit statusMessage(QStringLiteral("工程已保存"), false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::saveAs(const QString& filePath) {
    auto res = session_.saveAs(fromQString(filePath));
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else {
        emit statusMessage(QStringLiteral("工程已保存至: ") + filePath, false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::execute(std::unique_ptr<app::EditorCommand> cmd,
                                                     bool allowMerge) {
    const std::string desc = cmd ? cmd->description() : std::string{};
    auto res = session_.execute(std::move(cmd), allowMerge);
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else if (!desc.empty()) {
        emit statusMessage(toQString(desc), false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::undo() {
    const std::string desc = session_.undoText();
    auto res = session_.undo();
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else {
        emit statusMessage(QStringLiteral("已撤销: ") + toQString(desc), false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::redo() {
    const std::string desc = session_.redoText();
    auto res = session_.redo();
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    } else {
        emit statusMessage(QStringLiteral("已重做: ") + toQString(desc), false);
    }
    return res;
}

core::OperationResult<void> QtSessionBridge::setActiveLayout(const QString& layoutId) {
    QScopedValueRollback<bool> switching(switchingActiveLayout_, true);
    auto res = session_.setActiveLayout(fromQString(layoutId));
    if (!res.success) {
        emit statusMessage(toQString(res.errorMessage), true);
    }
    return res;
}

QString QtSessionBridge::toQString(const std::string& s) {
    return QString::fromUtf8(s.data(), static_cast<int>(s.size()));
}

std::string QtSessionBridge::fromQString(const QString& s) {
    const QByteArray utf8 = s.toUtf8();
    return std::string(utf8.constData(), static_cast<std::size_t>(utf8.size()));
}

QString QtSessionBridge::formatDuration(core::Duration d) {
    const int64_t secs = d.seconds < 0 ? 0 : d.seconds;
    const int64_t mins = secs / 60;
    const int64_t rem = secs % 60;
    return QStringLiteral("%1:%2")
        .arg(mins, 2, 10, QLatin1Char('0'))
        .arg(rem, 2, 10, QLatin1Char('0'));
}

std::optional<core::Duration> QtSessionBridge::parseDuration(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    const QStringList parts = trimmed.split(QLatin1Char(':'));
    if (parts.size() == 1) {
        bool ok = false;
        const int64_t mins = parts[0].toLongLong(&ok);
        if (ok && mins >= 0) {
            return core::Duration{mins * 60};
        }
        return std::nullopt;
    }
    if (parts.size() == 2) {
        bool okM = false, okS = false;
        const int64_t mins = parts[0].toLongLong(&okM);
        const int64_t secs = parts[1].toLongLong(&okS);
        if (okM && okS && mins >= 0 && secs >= 0 && secs < 60) {
            return core::Duration{mins * 60 + secs};
        }
        return std::nullopt;
    }
    return std::nullopt;
}

void QtSessionBridge::onAutoRecoveryTimeout() {
    if (!session_.recoveryRequired() && session_.isDirty() && !session_.filePath().empty()) {
        session_.saveRecoverySnapshot();
    }
}

}  // namespace topodia::gui
