#pragma once

#include "core/Data.h"
#include "gui/QtSessionBridge.h"
#include "logic/ConflictChecker.h"
#include "logic/TimeUtils.h"

#include <QColor>
#include <QString>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace railweave::gui {

inline QString conflictTypeDisplay(logic::GlobalConflictType type) {
    switch (type) {
        case logic::GlobalConflictType::SingleTrackHeadOn:
            return QStringLiteral("单线对向相撞");
        case logic::GlobalConflictType::HeadwayViolation:
            return QStringLiteral("追踪间隔不足");
        case logic::GlobalConflictType::IllegalOvertake:
            return QStringLiteral("区间越行");
        case logic::GlobalConflictType::PlatformOverlap:
            return QStringLiteral("同站台冲突");
    }
    return QStringLiteral("未知冲突");
}

inline QColor conflictTypeColor(logic::GlobalConflictType type) {
    switch (type) {
        case logic::GlobalConflictType::SingleTrackHeadOn:
            return QColor(QStringLiteral("#DC2626"));
        case logic::GlobalConflictType::IllegalOvertake:
            return QColor(QStringLiteral("#D97706"));
        case logic::GlobalConflictType::HeadwayViolation:
            return QColor(QStringLiteral("#2563EB"));
        case logic::GlobalConflictType::PlatformOverlap:
            return QColor(QStringLiteral("#7C3AED"));
    }
    return QColor(QStringLiteral("#334155"));
}

inline QString formatSecondsText(int64_t sec) {
    return QStringLiteral("%1 (%2s)")
        .arg(QtSessionBridge::formatDuration(core::Duration{sec}))
        .arg(sec);
}

inline QString formatTimeWindow(int64_t startSec, int64_t endSec) {
    const QString s = QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(core::ServiceTime{startSec}));
    const QString e = QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(core::ServiceTime{endSec}));
    return (s == e) ? s : (s + QStringLiteral(" - ") + e);
}

inline QString stationDisplayLabel(const core::ProjectDocument& doc, const core::StationID& sid) {
    if (const core::Station* st = doc.railwayNetwork.getStation(sid)) {
        if (!st->name.empty()) {
            return QtSessionBridge::toQString(st->name);
        }
    }
    return QtSessionBridge::toQString(sid);
}

inline QString sectionDisplayLabel(const core::ProjectDocument& doc, const core::SectionID& secId) {
    if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
        const QString sName = sec->name.empty() ? QtSessionBridge::toQString(secId)
                                                : QtSessionBridge::toQString(sec->name);
        const QString stA = stationDisplayLabel(doc, sec->startStationId);
        const QString stB = stationDisplayLabel(doc, sec->endStationId);
        return QStringLiteral("%1 (%2 - %3)").arg(sName, stA, stB);
    }
    return QtSessionBridge::toQString(secId);
}

inline QString trainDisplayLabel(const core::ProjectDocument& doc, const core::TrainID& tid) {
    auto it = doc.trains.find(tid);
    if (it != doc.trains.end()) {
        if (!it->second.trainNumber.empty()) {
            return QtSessionBridge::toQString(it->second.trainNumber);
        }
    }
    return QtSessionBridge::toQString(tid);
}

inline void sortConflictsDeterministically(std::vector<logic::GlobalConflict>& conflicts) {
    std::sort(conflicts.begin(), conflicts.end(),
              [](const logic::GlobalConflict& a, const logic::GlobalConflict& b) {
                  if (a.startSeconds != b.startSeconds) {
                      return a.startSeconds < b.startSeconds;
                  }
                  if (a.endSeconds != b.endSeconds) {
                      return a.endSeconds < b.endSeconds;
                  }
                  if (a.type != b.type) {
                      return static_cast<int>(a.type) < static_cast<int>(b.type);
                  }
                  if (a.sectionId != b.sectionId) {
                      return a.sectionId < b.sectionId;
                  }
                  if (a.stationId != b.stationId) {
                      return a.stationId < b.stationId;
                  }
                  if (a.trainA != b.trainA) {
                      return a.trainA < b.trainA;
                  }
                  if (a.trainB != b.trainB) {
                      return a.trainB < b.trainB;
                  }
                  return a.conflictKey < b.conflictKey;
              });
}

}  // namespace railweave::gui
