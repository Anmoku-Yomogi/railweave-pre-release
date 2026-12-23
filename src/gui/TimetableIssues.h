#pragma once
#include "gui/QtSessionBridge.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <functional>
#include <map>
#include <set>

namespace railweave::gui::timetable {

inline QString validationText(const core::ValidationResult& issue) {
    if (issue.errorCode == "MISSING_REQUIRED_TIME") return QStringLiteral("缺少到达或出发时刻");
    if (issue.errorCode == "ARRIVAL_AFTER_DEPARTURE") return QStringLiteral("到达时刻晚于出发时刻");
    if (issue.errorCode == "LONG_DWELL_TIME") return QStringLiteral("停站时长超过设定值");
    if (issue.errorCode == "TIME_INVERSION_ALONG_ROUTE") return QStringLiteral("时刻早于前站");
    if (issue.errorCode == "ZERO_SECTION_RUN_TIME") return QStringLiteral("区间运行时长为零");
    if (issue.errorCode == "TOTAL_DURATION_EXCEEDS_24H") return QStringLiteral("总历时超过 24 小时");
    if (issue.errorCode == "PASS_HAS_ARRIVAL_TIME") return "通过站不应填写到达时刻";
    if (issue.errorCode == "STOP_TYPE_NONE_HAS_TIME") return "未设停站类型的站次含有时刻";
    return QtSessionBridge::toQString(issue.message);
}

inline QWidget* revealBar(QWidget* parent, std::function<void()> restore) {
    auto bar = new QWidget(parent);
    bar->setObjectName("tempRevealBar");
    auto layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0,0,0,0);
    layout->addWidget(new QLabel("临时显示非停车站", bar), 1);
    auto button = new QPushButton("恢复筛选", bar);
    button->setObjectName("restoreFilterBtn");
    QObject::connect(button, &QPushButton::clicked, parent, std::move(restore));
    layout->addWidget(button);
    bar->hide();
    return bar;
}

inline void populate(QTreeWidget* tree, const core::ProjectDocument& doc, const core::Train& train,
                     const std::vector<core::ValidationResult>& checks,
                     std::set<core::OccurrenceID>& revealed) {
    tree->clear();
    tree->setHeaderHidden(true);
    tree->setIndentation(14);
    auto errors = new QTreeWidgetItem(tree);
    auto warnings = new QTreeWidgetItem(tree);
    std::map<core::OccurrenceID, size_t> byId;
    const auto& records = train.schedule.records;
    for (size_t i = 0; i < records.size(); ++i) byId.emplace(records[i].occurrenceId, i);
    std::set<core::OccurrenceID> remaining;
    for (const auto& check : checks) {
        auto item = new QTreeWidgetItem(check.severity == core::ValidationSeverity::BusinessWarning
                                        ? warnings : errors);
        QString text = validationText(check);
        const auto& ids = check.relatedEntityIds;
        auto it = ids.size() > 1 ? byId.find(ids[1]) : byId.end();
        if (it != byId.end()) {
            const auto& rec = records[it->second];
            const auto st = doc.railwayNetwork.getStation(rec.stationId);
            text.prepend(QString("%1. %2 · ").arg(it->second+1)
                         .arg(QtSessionBridge::toQString(st ? st->name : rec.stationId)));
            const auto code = QtSessionBridge::toQString(check.errorCode);
            int column = 4;
            if (code.contains("TRACK") || code.contains("PLATFORM")) column = 8;
            else if (code.contains("DWELL")) column = 6;
            else if (!code.contains("ARRIVAL") && (code.contains("DEPARTURE") ||
                     rec.stopType == core::StopType::Pass || !it->second ||
                     (rec.arrivalTime && !rec.departureTime && it->second+1 < records.size())))
                column = 5;
            item->setData(0, Qt::UserRole, QtSessionBridge::toQString(rec.occurrenceId));
            item->setData(0, Qt::UserRole+1, column);
            if (revealed.count(rec.occurrenceId) && rec.stopType != core::StopType::Stop)
                remaining.insert(rec.occurrenceId);
        }
        item->setText(0, text);
        item->setToolTip(0, text);
    }
    revealed.swap(remaining);
    errors->setText(0, QString("错误 (%1)").arg(errors->childCount()));
    warnings->setText(0, QString("警告 (%1)").arg(warnings->childCount()));
    tree->expandAll();
}
} // namespace railweave::gui::timetable
