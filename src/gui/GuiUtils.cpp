#include "gui/GuiUtils.h"

#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"

#include <QComboBox>
#include <QStandardItemModel>

#include <QAbstractItemView>
#include <QAction>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QRectF>
#include <QRegularExpression>
#include <QTableWidget>
#include <cmath>
#include <cstdio>

namespace topodia::gui {

void appendStationRows(QComboBox* combo, const std::vector<const core::Station*>& stations,
                       const core::StationLevelConfig& levels) {
    QList<QStandardItem*> rows;
    rows.reserve(stations.size());
    for (const auto* station : stations) {
        auto* item = new QStandardItem(formatStationSearchLabel(*station, &levels));
        item->setData(QtSessionBridge::toQString(station->id), Qt::UserRole);
        rows.append(item);
    }
    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
    model->invisibleRootItem()->appendRows(rows);
}

void StayOpenMenu::mouseReleaseEvent(QMouseEvent* event) {
    QAction* act = activeAction();
    if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
        act->trigger();
        event->accept();
        return;
    }
    QMenu::mouseReleaseEvent(event);
}

void StayOpenMenu::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
        event->key() == Qt::Key_Space) {
        QAction* act = activeAction();
        if (act && act->isEnabled() && !act->menu() && act->property("stayOpen").toBool()) {
            act->trigger();
            event->accept();
            return;
        }
    }
    QMenu::keyPressEvent(event);
}

QString GuiFileFilters::kProjectOpen() {
    return QStringLiteral("TopoDia 工程 (*.tdproj);;JSON 文件 (*.json);;所有文件 (*.*)");
}

QString GuiFileFilters::kProjectSave() {
    return kProjectOpen();
}

QString GuiFileFilters::kNimbySave() {
    return QStringLiteral("NIMBY Rails 存档 (*.nimbyrails5);;所有文件 (*.*)");
}

QString GuiFileFilters::kPngImage() {
    return QStringLiteral("PNG 图片 (*.png)");
}

QIcon makeColorSwatchIcon(const QColor& color, int sizePx) {
    const int sz = sizePx > 4 ? sizePx : 12;
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor("#CBD5E1"), 0.8));
    p.setBrush(color.isValid() ? color : QColor("#475569"));
    p.drawRoundedRect(QRectF(1.0, 1.0, static_cast<double>(sz) - 2.0,
                             static_cast<double>(sz) - 2.0),
                      2.5, 2.5);
    return QIcon(pm);
}

QString formatStationLabel(const core::RailwayNetwork& net,
                           const core::StationID& id,
                           bool tagSignalBox) {
    const core::Station* st = net.getStation(id);
    if (!st) {
        return QtSessionBridge::toQString(id);
    }
    const QString name = QtSessionBridge::toQString(st->name);
    if (tagSignalBox && st->isDepot()) return QStringLiteral("[库] ") + name;
    if (tagSignalBox && st->isSignalBox()) {
        return QStringLiteral("[信] %1").arg(name);
    }
    return name;
}

QString formatSectionLabel(const core::RailwayNetwork& net,
                           const core::SectionID& id,
                           bool includeSectionNet) {
    const core::Section* sec = net.getSection(id);
    if (!sec) {
        return QtSessionBridge::toQString(id);
    }
    const QString secName = sec->name.empty() ? QtSessionBridge::toQString(sec->id)
                                              : QtSessionBridge::toQString(sec->name);
    if (includeSectionNet) {
        if (const core::SectionNet* snet = net.getSectionNet(sec->sectionNetId)) {
            return QStringLiteral("%1 [%2]").arg(secName, QtSessionBridge::toQString(snet->name));
        }
    }
    return secName;
}

QString formatTrainLabel(const core::ProjectDocument& doc,
                         const core::Train& tr,
                         bool includeRouteFallback) {
    QString label = QtSessionBridge::toQString(tr.trainNumber);
    if (!tr.trainName.empty()) {
        label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(tr.trainName));
    } else if (includeRouteFallback && tr.route.occurrences.size() >= 2) {
        label += QStringLiteral(" (%1 → %2)")
                     .arg(formatStationLabel(doc.railwayNetwork,
                                             tr.route.occurrences.front().stationId))
                     .arg(formatStationLabel(doc.railwayNetwork,
                                             tr.route.occurrences.back().stationId));
    }
    if (tr.isTemplateOnly) {
        label += QStringLiteral(" [模板]");
    }
    return label;
}

QString formatDurationHms(core::Duration dur) {
    const int64_t secs = dur.seconds < 0 ? 0 : dur.seconds;
    const int64_t hours = secs / 3600;
    const int64_t mins = (secs % 3600) / 60;
    const int64_t remSecs = secs % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld",
                  static_cast<long long>(hours),
                  static_cast<long long>(mins),
                  static_cast<long long>(remSecs));
    return QString::fromLatin1(buf);
}

void splitTrainNumberPrefix(const QString& src,
                            QString& prefixOut,
                            int& numberOut,
                            int& widthOut) {
    const QRegularExpression re(QStringLiteral("^([^0-9]*)([0-9]+)$"));
    const auto match = re.match(src.trimmed());
    if (match.hasMatch()) {
        prefixOut = match.captured(1);
        const QString numStr = match.captured(2);
        numberOut = numStr.toInt();
        widthOut = numStr.length();
    } else {
        prefixOut = src.trimmed() + QStringLiteral("_");
        numberOut = 1;
        widthOut = 1;
    }
}

QString formatTrainNumberWithSeq(const QString& prefix, int num, int width) {
    return prefix + QStringLiteral("%1").arg(num, width, 10, QLatin1Char('0'));
}

QPointF unitNormal(const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) {
        return QPointF(0.0, -1.0);
    }
    return QPointF(-dy / len, dx / len);
}

QColor deterministicNetColor(const std::string& netId) {
    static constexpr const char* kPalette[] = {
        "#E60033", "#0072CE", "#009A44", "#F59E0B",
        "#7C3AED", "#0891B2", "#EA580C", "#475569"
    };
    if (netId.empty() || netId == core::RailwayNetwork::kDefaultNetId) {
        return QColor("#E60033");
    }
    std::size_t hash = 2166136261u;
    for (unsigned char c : netId) {
        hash ^= c;
        hash *= 16777619u;
    }
    return QColor(kPalette[hash % (sizeof(kPalette) / sizeof(kPalette[0]))]);
}

void configureStandardTable(QTableWidget* table) {
    if (!table) {
        return;
    }
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    if (table->verticalHeader()) {
        table->verticalHeader()->setVisible(false);
    }
}

}  // namespace topodia::gui
