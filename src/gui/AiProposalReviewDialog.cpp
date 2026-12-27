#include "gui/AiProposalReviewDialog.h"

#include "gui/AiMcpServer.h"
#include "gui/QtSessionBridge.h"
#include "logic/TimetableService.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>

namespace railweave::gui {
namespace {
using core::StopType;
QString q(const std::string& text) { return QString::fromStdString(text); }

QString displayTime(const std::optional<core::ServiceTime>& value) {
    return value ? q(value->format(true)) : QString();
}

QString listText(const app::AiChangeProposal& p, int index) {
    const auto status = p.hasBlockingErrors ? QStringLiteral(" · 校验未通过") :
        p.dependsOnEarlierPending ? QStringLiteral(" · 依赖前置提案（建议合并全部）") : QString();
    return QStringLiteral("#%1 %2   −%3 / +%4\n%5\n%6")
        .arg(index+1).arg((p.isHighRisk ? QStringLiteral("[高危] ") : QString())+q(p.title)+status).arg(p.resolvedConflictCount).arg(p.introducedConflictCount)
        .arg(q(p.sourceTool),q(p.summary).simplified().left(60));
}

QString oldStop(const core::ScheduleRecord& r) {
    QString type = r.stopType == StopType::Stop ? "停" : r.stopType == StopType::Pass ? "通" : "无";
    return type + " " + displayTime(r.arrivalTime) + " / " + displayTime(r.departureTime)
        + " " + q(r.trackId.value_or(r.platform));
}

QTableWidgetItem* item(const QString& text, bool editable = false) {
    auto* cell = new QTableWidgetItem(text);
    if (!editable) cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
    return cell;
}
}  // namespace

AiProposalReviewDialog::AiProposalReviewDialog(AiMcpServer* server, QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent),server_(server),bridge_(bridge) {
    setObjectName("dlgAiProposalReview");
    setWindowTitle(tr("AI 修改总览"));
    resize(1130,660);
    auto* layout = new QVBoxLayout(this);
    auto* split = new QSplitter;
    layout->addWidget(split,1);
    list_ = new QListWidget;
    list_->setWordWrap(true);
    list_->setSpacing(4);
    split->addWidget(list_);
    auto* details = new QWidget;
    split->addWidget(details);
    split->setSizes({265,865});
    auto* right = new QVBoxLayout(details);
    title_ = new QLabel;
    title_->setTextFormat(Qt::PlainText);
    title_->setWordWrap(true);
    right->addWidget(title_);
    summary_ = new QTextEdit;
    summary_->setReadOnly(true);
    summary_->setMaximumHeight(145);
    right->addWidget(summary_);
    fields_ = new QWidget;
    auto* grid = new QGridLayout(fields_);
    grid->setContentsMargins(0,0,0,0);
    number_ = new QLineEdit;
    number_->setObjectName("aiTrainNumber");
    name_ = new QLineEdit;
    type_ = new QComboBox;
    formation_ = new QLineEdit;
    grid->addWidget(new QLabel(tr("车次号")),0,0);
    grid->addWidget(number_,0,1);
    grid->addWidget(new QLabel(tr("列车名")),0,2);
    grid->addWidget(name_,0,3);
    grid->addWidget(new QLabel(tr("列车种别")),1,0);
    grid->addWidget(type_,1,1);
    grid->addWidget(new QLabel(tr("编组")),1,2);
    grid->addWidget(formation_,1,3);
    right->addWidget(fields_);
    table_ = new QTableWidget;
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setStretchLastSection(true);
    right->addWidget(table_,1);
    auto* buttons = new QHBoxLayout;
    layout->addLayout(buttons);
    auto* discard = new QPushButton(tr("删除/丢弃当前"));
    discard->setObjectName("btnDiscardAiProposal");
    auto* merge = new QPushButton(tr("合并当前提案（可撤销）"));
    merge->setObjectName("btnMergeAiProposal");
    auto* all = new QPushButton(tr("合并全部（单步可撤销）"));
    all->setObjectName("btnMergeAllAiProposals");
    auto* close = new QPushButton(tr("关闭"));
    for (auto* button : {discard,merge,all,close}) button->setAutoDefault(false);
    buttons->addWidget(discard);
    buttons->addStretch();
    buttons->addWidget(merge);
    buttons->addWidget(all);
    buttons->addWidget(close);
    connect(close,&QPushButton::clicked,this,&QDialog::accept);
    connect(discard,&QPushButton::clicked,this,[this] {
        if (server_->service().removePendingProposal(current_.id)) emit server_->proposalsChanged();
    });
    connect(merge,&QPushButton::clicked,this,[this] { this->merge(false); });
    connect(all,&QPushButton::clicked,this,[this] { this->merge(true); });
    connect(server_,&AiMcpServer::proposalsChanged,this,[this] {
        if (!publishingEdit_) refreshList();
    });
    connect(list_,&QListWidget::currentRowChanged,this,[this](int row) {
        auto& service = server_->service();
        service.revalidateAllProposals(bridge_->document(),bridge_->activeLayoutId(),server_->policy());
        for (int i=0; i<list_->count(); ++i)
            list_->item(i)->setText(listText(service.pendingProposals().at(size_t(i)),i));
        selectProposal(row);
    });
    connect(table_,&QTableWidget::cellChanged,this,&AiProposalReviewDialog::applyEdits);
    connect(type_,&QComboBox::currentIndexChanged,this,&AiProposalReviewDialog::applyEdits);
    for (auto* field : {number_,name_,formation_})
        connect(field,&QLineEdit::textChanged,this,&AiProposalReviewDialog::applyEdits);
    refreshList();
}

void AiProposalReviewDialog::refreshList() {
    server_->service().revalidateAllProposals(bridge_->document(),bridge_->activeLayoutId(),server_->policy());
    QSignalBlocker blocker(list_);
    list_->clear();
    int selected = -1;
    for (auto& p : server_->service().pendingProposals()) {
        if (p.id == current_.id) selected = list_->count();
        list_->addItem(listText(p,list_->count()));
    }
    if (selected >= 0) {
        list_->setCurrentRow(selected);
        current_ = server_->service().pendingProposals().at(size_t(selected));
        showSummary();
        return;  // An incoming proposal must not replace an in-progress edit.
    }
    list_->setCurrentRow(list_->count() ? 0 : -1);
    selectProposal(list_->currentRow());
}

void AiProposalReviewDialog::selectProposal(int row) {
    loading_ = true;
    invalidTime_ = false;
    table_->clear();
    table_->setRowCount(0);
    fields_->hide();
    current_ = {};
    if (row < 0) {
        title_->setText(tr("暂无待审 AI 修改"));
        summary_->clear();
        loading_ = false;
        return;
    }
    current_ = server_->service().pendingProposals().at(size_t(row));
    if (current_.kind == app::AiProposalKind::CustomMacro) {
        table_->setColumnCount(3);
        table_->setHorizontalHeaderLabels({tr("项目"),tr("原值"),tr("提案")});
        for (auto& diff : current_.diffRows) {
            int i = table_->rowCount();
            table_->insertRow(i);
            table_->setItem(i,0,item(q(diff.label)));
            table_->setItem(i,1,item(q(diff.beforeText)));
            table_->setItem(i,2,item(q(diff.afterText)));
        }
    } else if (current_.candidateTrain) {
        const auto draft = server_->service().buildEffectiveDocument(bridge_->document(),bridge_->activeLayoutId(),size_t(row));
        fields_->show();
        const auto& train = *current_.candidateTrain;
        number_->setText(q(train.trainNumber));
        name_->setText(q(train.trainName));
        formation_->setText(q(train.formation));
        type_->clear();
        type_->addItem(tr("未指定"),QString());
        for (auto& [id,t] : draft.trainTypes) type_->addItem(q(t.name),q(id));
        if (type_->findData(q(train.trainTypeId)) < 0)
            type_->addItem(tr("未知种别 ") + q(train.trainTypeId),q(train.trainTypeId));
        type_->setCurrentIndex(type_->findData(q(train.trainTypeId)));
        table_->setColumnCount(6);
        table_->setHorizontalHeaderLabels({tr("站名"),tr("原停站/时刻"),tr("提案停站类型"),
                                          tr("提案到达"),tr("提案出发"),tr("股道")});
        for (const auto& r : train.schedule.records) {
            const int i = table_->rowCount();
            table_->insertRow(i);
            auto* station = draft.railwayNetwork.getStation(r.stationId);
            table_->setItem(i,0,item(q(station ? station->name : r.stationId)));
            const auto& old = current_.originalTrain;
            table_->setItem(i,1,item(old && size_t(i) < old->schedule.records.size() ?
                oldStop(old->schedule.records[i]) : "—"));
            auto* stop = new QComboBox;
            stop->addItems({tr("停站"),tr("通过"),tr("无")});
            stop->setCurrentIndex(int(r.stopType));
            table_->setCellWidget(i,2,stop);
            table_->setItem(i,3,item(displayTime(r.arrivalTime),true));
            table_->setItem(i,4,item(displayTime(r.departureTime),true));
            auto* track = new QComboBox;
            track->addItem(tr("未指定"),QString());
            if (station) for (auto& t : station->yard.tracks) track->addItem(q(t.displayLabel()),q(t.id));
            if (r.trackId && track->findData(q(*r.trackId)) < 0) track->addItem(q(*r.trackId),q(*r.trackId));
            track->setCurrentIndex(track->findData(q(r.trackId.value_or(""))));
            track->setEditable(true);
            if (!r.trackId && !r.platform.empty()) track->setEditText(q(r.platform));
            table_->setCellWidget(i,5,track);
            connect(stop,&QComboBox::currentIndexChanged,this,&AiProposalReviewDialog::applyEdits);
            connect(track,&QComboBox::currentTextChanged,this,&AiProposalReviewDialog::applyEdits);
        }
    }
    loading_ = false;
    showSummary();
}

void AiProposalReviewDialog::applyEdits() {
    if (loading_ || !current_.candidateTrain || current_.kind == app::AiProposalKind::CustomMacro) return;
    QSignalBlocker blocker(table_);
    auto& train = *current_.candidateTrain;
    train.trainNumber = number_->text().trimmed().toStdString();
    train.trainName = name_->text().toStdString();
    train.formation = formation_->text().toStdString();
    train.trainTypeId = type_->currentData().toString().toStdString();
    invalidTime_ = false;
    for (int i=0; i<table_->rowCount(); ++i) {
        auto& r = train.schedule.records[i];
        auto* stop = qobject_cast<QComboBox*>(table_->cellWidget(i,2));
        r.stopType = static_cast<StopType>(stop->currentIndex());
        auto readTime = [&](int col, std::optional<core::ServiceTime>& value, bool enabled) {
            auto* cell = table_->item(i,col);
            if (!enabled) cell->setText({});
            auto text = cell->text().trimmed();
            if (text.isEmpty()) value.reset();
            else {
                auto parsed = logic::TimeParser::parseServiceTime(text.toStdString());
                if (parsed.success) value = parsed.value;
                else invalidTime_ = true;
            }
        };
        readTime(3,r.arrivalTime,i > 0 && r.stopType == StopType::Stop);
        readTime(4,r.departureTime,i+1 < table_->rowCount() && r.stopType != StopType::None);
        auto* track = qobject_cast<QComboBox*>(table_->cellWidget(i,5));
        auto text = track->currentText();
        int index = track->findText(text);
        if (index < 0) {
            r.trackId.reset();
            r.platform = text.toStdString();
        } else {
            const auto id = track->itemData(index).toString().toStdString();
            if (id != r.trackId.value_or("")) {
                r.platform.clear();
                r.trackId = id.empty() ? std::nullopt : std::optional<std::string>(id);
            }
        }
    }
    if (!invalidTime_ && server_->service().updatePendingProposal(current_,bridge_->document(),server_->policy(),
                                                                  bridge_->activeLayoutId())) {
        // The service already revalidated every row. Preserve the active cell editor.
        const auto& pending = server_->service().pendingProposals();
        current_ = pending.at(size_t(list_->currentRow()));
        for (int i=0; i<list_->count(); ++i)
            list_->item(i)->setText(listText(pending.at(size_t(i)),i));
        publishingEdit_ = true;
        emit server_->proposalsChanged();
        publishingEdit_ = false;
    }
    showSummary();
}

void AiProposalReviewDialog::showSummary() {
    const bool blocked = invalidTime_ || current_.hasBlockingErrors;
    title_->setStyleSheet(blocked ? "font-weight: bold; color: #dc3545" : "font-weight: bold; color: #159563");
    title_->setText(q(current_.title) + (blocked ? tr(" · 校验未通过") : current_.dependsOnEarlierPending ?
        tr(" · 依赖前置提案（建议合并全部）") : tr(" · 可合并")));
    QStringList lines{tr("预计消除 %1 项冲突，新增 %2 项").arg(current_.resolvedConflictCount)
                      .arg(current_.introducedConflictCount)};
    if (current_.isHighRisk) lines.prepend(tr("⚠ 高危操作警告：") + q(current_.highRiskReason));
    if (invalidTime_) lines << tr("时刻格式无效，请输入 HH:mm 或 HH:mm:ss。");
    if (current_.originalTrain && current_.candidateTrain) {
        auto& old = *current_.originalTrain;
        lines << tr("原车次 %1  %2  %3  %4").arg(q(old.trainNumber),q(old.trainName),q(old.trainTypeId),q(old.formation))
              << tr("方向 %1 → %2").arg(q(old.directionLabel),q(current_.candidateTrain->directionLabel));
    }
    for (auto& issue : current_.validationIssues) lines << q(issue);
    for (auto& line : current_.conflictSummaryLines) lines << q(line);
    lines << tr("修改理由  ") + q(current_.summary);
    summary_->setPlainText(lines.join('\n'));
}

void AiProposalReviewDialog::merge(bool all) {
    if (current_.id.empty()) return;
    auto& service = server_->service();
    std::string error;
    if (invalidTime_) {
        error = "时刻格式无效，请先修正后再合并。";
        service.recordMergeFailure(current_.id,error);
    } else {
        auto cmd = all ? service.buildMergeAllProposalsCommand(bridge_->document(),bridge_->activeLayoutId(),&error)
                       : service.buildMergeProposalCommand(current_.id,bridge_->document(),bridge_->activeLayoutId(),&error);
        if (cmd) {
            QStringList risks;
            for (const auto& p : service.pendingProposals()) {
                if (p.isHighRisk && (all || p.id == current_.id))
                    risks << q(p.title) + QStringLiteral(" — ") + q(p.highRiskReason);
            }
            if (!risks.isEmpty()) {
                QMessageBox confirm(QMessageBox::Warning,tr("确认合并高危 AI 修改"),QString(),
                                    QMessageBox::NoButton,this);
                confirm.setObjectName("msgAiHighRiskConfirm");
                confirm.setTextFormat(Qt::PlainText);
                confirm.setText(risks.join('\n'));
                auto* accept = confirm.addButton(tr("确认合并高危修改"),QMessageBox::AcceptRole);
                auto* cancel = confirm.addButton(tr("取消"),QMessageBox::RejectRole);
                confirm.setDefaultButton(cancel);
                confirm.setEscapeButton(cancel);
                // A new MCP request can change the pending set during the modal event loop.
                connect(server_,&AiMcpServer::proposalsChanged,&confirm,&QDialog::reject);
                confirm.exec();
                if (confirm.clickedButton() != accept) return;
            }
            auto result = bridge_->execute(std::move(cmd),false);
            if (result.success) {
                if (all) service.clearPendingProposals();
                else service.removePendingProposal(current_.id);
                emit server_->proposalsChanged();
                return;
            }
            error = result.errorMessage;
            if (all) server_->recordGuiDiagnostic("merge_error",tr("合并全部失败"),q(error));
            else service.recordMergeFailure(current_.id,error);
        }
    }
    refreshList();
    QMessageBox::warning(this,tr("无法合并"),q(error));
}
}  // namespace railweave::gui
