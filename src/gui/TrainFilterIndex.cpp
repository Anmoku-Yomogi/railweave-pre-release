#include "gui/TrainFilterIndex.h"

#include "app/TrainCommands.h"
#include "gui/QtSessionBridge.h"

#include <QAction>
#include <QMenu>
#include <QObject>
#include <QStringList>
#include <algorithm>
#include <cctype>
#include <map>
#include <vector>

namespace railweave::gui {

namespace {

bool iequalsAscii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

}  // namespace

int effectiveTrainTypeLevel(const core::ProjectDocument& doc, const core::TrainTypeID& typeId) {
    if (typeId.empty()) return 0;
    return doc.getEffectiveTrainTypeLevel(typeId).value_or(0);
}

bool trainMatchesNumberRange(const std::string& trainNumber, const core::TrainNumberRange& range) {
    if (trainNumber.size() <= range.prefix.size()) return false;
    if (!iequalsAscii(trainNumber.substr(0, range.prefix.size()), range.prefix)) {
        return false;
    }
    const std::string numPart = trainNumber.substr(range.prefix.size());
    for (unsigned char ch : numPart) {
        if (!std::isdigit(ch)) return false;
    }
    int parsed = 0;
    try {
        parsed = std::stoi(numPart);
    } catch (...) {
        return false;
    }
    const int lo = std::min(range.startNumber, range.endNumber);
    const int hi = std::max(range.startNumber, range.endNumber);
    if (parsed < lo || parsed > hi) return false;
    if (range.step > 1 && ((parsed - range.startNumber) % range.step) != 0) {
        return false;
    }
    return true;
}

TrainFilterPrecomputed buildTrainFilterPrecomputed(const core::ProjectDocument& doc,
                                                   const TrainFilterCriteria& criteria) {
    TrainFilterPrecomputed out;
    if (criteria.lineId.has_value()) {
        out.hasLine = true;
        if (const core::Line* line = doc.railwayNetwork.getLine(*criteria.lineId)) {
            out.lineValid = true;
            out.lineSectionIds.reserve(line->sectionIds.size());
            for (const auto& sid : line->sectionIds) {
                out.lineSectionIds.insert(sid);
            }
            out.lineStationIds.reserve(line->stationIds.size());
            for (const auto& stId : line->stationIds) {
                out.lineStationIds.insert(stId);
            }
        }
    }
    return out;
}

bool trainMatchesCriteria(const core::ProjectDocument& doc,
                          const core::Train& tr,
                          const TrainFilterCriteria& criteria,
                          const TrainFilterPrecomputed& precomputed) {
    if (criteria.lineId.has_value()) {
        if (!precomputed.hasLine || !precomputed.lineValid) return false;
        bool onLine = false;
        for (const auto& secId : tr.route.sectionIds) {
            if (precomputed.lineSectionIds.count(secId) > 0) {
                onLine = true;
                break;
            }
        }
        if (!onLine && tr.route.sectionIds.empty() && tr.route.occurrences.size() >= 2) {
            int stHits = 0;
            for (const auto& occ : tr.route.occurrences) {
                if (precomputed.lineStationIds.count(occ.stationId) > 0) {
                    ++stHits;
                    if (stHits >= 2) break;
                }
            }
            onLine = (stHits >= 2);
        }
        if (!onLine) return false;
    }

    if (criteria.typeLevel.has_value()) {
        if (tr.trainTypeId.empty()) return false;
        const auto lvl = doc.getEffectiveTrainTypeLevel(tr.trainTypeId);
        if (!lvl.has_value() || *lvl != *criteria.typeLevel) {
            return false;
        }
    }

    if (criteria.numberRangeId.has_value()) {
        auto it = doc.trainNumberRanges.find(*criteria.numberRangeId);
        if (it == doc.trainNumberRanges.end()) return false;
        if (!trainMatchesNumberRange(tr.trainNumber, it->second)) {
            return false;
        }
    }

    return true;
}

QString formatTrainFilterSummary(const core::ProjectDocument& doc,
                                 const TrainFilterCriteria& criteria) {
    QStringList parts;
    if (criteria.lineId.has_value()) {
        if (const core::Line* ln = doc.railwayNetwork.getLine(*criteria.lineId)) {
            parts << QStringLiteral("线路:%1").arg(QtSessionBridge::toQString(ln->name));
        } else {
            parts << QStringLiteral("线路:%1").arg(QtSessionBridge::toQString(*criteria.lineId));
        }
    }
    if (criteria.typeLevel.has_value()) {
        parts << QStringLiteral("等级:%1").arg(*criteria.typeLevel);
    }
    if (criteria.numberRangeId.has_value()) {
        if (auto it = doc.trainNumberRanges.find(*criteria.numberRangeId);
            it != doc.trainNumberRanges.end()) {
            parts << QStringLiteral("号段:%1").arg(QtSessionBridge::toQString(it->second.label));
        } else {
            parts << QStringLiteral("号段:%1")
                         .arg(QtSessionBridge::toQString(*criteria.numberRangeId));
        }
    }
    return parts.join(QStringLiteral(" · "));
}

void populateTrainFilterMenu(QMenu* menu,
                             const core::ProjectDocument& doc,
                             const TrainFilterCriteria& current,
                             const std::function<void(TrainFilterCriteria)>& onChanged) {
    if (!menu) return;
    menu->clear();

    // 1. 按线路筛选
    QMenu* lineMenu = menu->addMenu(QStringLiteral("按线路筛选"));
    {
        QAction* allAct = lineMenu->addAction(QStringLiteral("全部线路"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.lineId.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.lineId.reset();
            onChanged(next);
        });
        lineMenu->addSeparator();

        std::vector<const core::Line*> lines;
        for (const auto& [lid, ln] : doc.railwayNetwork.lines()) {
            (void)lid;
            lines.push_back(&ln);
        }
        std::sort(lines.begin(), lines.end(), [](const core::Line* a, const core::Line* b) {
            if (a->name != b->name) return a->name < b->name;
            return a->id < b->id;
        });
        if (lines.empty()) {
            QAction* emptyAct = lineMenu->addAction(QStringLiteral("(暂无线路)"));
            emptyAct->setEnabled(false);
        } else {
            for (const core::Line* ln : lines) {
                QAction* act = lineMenu->addAction(QtSessionBridge::toQString(ln->name));
                act->setCheckable(true);
                act->setChecked(current.lineId.has_value() && *current.lineId == ln->id);
                const core::LineID lid = ln->id;
                QObject::connect(act, &QAction::triggered, menu, [current, lid, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.lineId.has_value() && *next.lineId == lid) {
                        next.lineId.reset();
                    } else {
                        next.lineId = lid;
                    }
                    onChanged(next);
                });
            }
        }
    }

    // 2. 按种别等级筛选
    QMenu* levelMenu = menu->addMenu(QStringLiteral("按种别等级筛选"));
    {
        QAction* allAct = levelMenu->addAction(QStringLiteral("全部等级"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.typeLevel.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.typeLevel.reset();
            onChanged(next);
        });
        levelMenu->addSeparator();

        std::map<int, QStringList> namesByLevel;
        for (const auto& [tid, tt] : doc.trainTypes) {
            (void)tid;
            const int effLvl = effectiveTrainTypeLevel(doc, tt.id);
            const bool isTop = !tt.parentTypeId.has_value() || tt.parentTypeId->empty() ||
                               doc.trainTypes.count(*tt.parentTypeId) == 0;
            if (isTop || !namesByLevel.count(effLvl)) {
                namesByLevel[effLvl].append(QtSessionBridge::toQString(tt.name));
            }
        }
        if (namesByLevel.empty()) {
            QAction* emptyAct = levelMenu->addAction(QStringLiteral("(暂无种别等级)"));
            emptyAct->setEnabled(false);
        } else {
            for (auto it = namesByLevel.rbegin(); it != namesByLevel.rend(); ++it) {
                const int lvl = it->first;
                QStringList sampleNames = it->second;
                sampleNames.removeDuplicates();
                if (sampleNames.size() > 3) {
                    sampleNames = sampleNames.mid(0, 3);
                    sampleNames.append(QStringLiteral("…"));
                }
                const QString label = QStringLiteral("等级 %1（%2）")
                                          .arg(lvl)
                                          .arg(sampleNames.join(QStringLiteral("、")));
                QAction* act = levelMenu->addAction(label);
                act->setCheckable(true);
                act->setChecked(current.typeLevel.has_value() && *current.typeLevel == lvl);
                QObject::connect(act, &QAction::triggered, menu, [current, lvl, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.typeLevel.has_value() && *next.typeLevel == lvl) {
                        next.typeLevel.reset();
                    } else {
                        next.typeLevel = lvl;
                    }
                    onChanged(next);
                });
            }
        }
    }

    // 3. 按车次号段筛选
    QMenu* rangeMenu = menu->addMenu(QStringLiteral("按号段筛选"));
    {
        QAction* allAct = rangeMenu->addAction(QStringLiteral("全部号段"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.numberRangeId.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.numberRangeId.reset();
            onChanged(next);
        });
        rangeMenu->addSeparator();

        const auto ranges = app::sortedNumberRangesHierarchical(doc);
        if (ranges.empty()) {
            QAction* emptyAct = rangeMenu->addAction(QStringLiteral("(暂无号段定义)"));
            emptyAct->setEnabled(false);
        } else {
            for (const core::TrainNumberRange* r : ranges) {
                const QString label = QtSessionBridge::toQString(
                    app::formatTrainNumberRangeTreeLabel(doc, *r));
                QAction* act = rangeMenu->addAction(label);
                act->setCheckable(true);
                act->setChecked(current.numberRangeId.has_value() && *current.numberRangeId == r->id);
                const core::NumberRangeID rid = r->id;
                QObject::connect(act, &QAction::triggered, menu, [current, rid, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.numberRangeId.has_value() && *next.numberRangeId == rid) {
                        next.numberRangeId.reset();
                    } else {
                        next.numberRangeId = rid;
                    }
                    onChanged(next);
                });
            }
        }
    }

    menu->addSeparator();
    QAction* clearAct = menu->addAction(QStringLiteral("清除全部筛选"));
    clearAct->setEnabled(current.isActive());
    QObject::connect(clearAct, &QAction::triggered, menu, [onChanged]() {
        onChanged(TrainFilterCriteria{});
    });
}

}  // namespace railweave::gui
