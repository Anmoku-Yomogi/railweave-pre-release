#include "import/NimbySaveTimetableImporter.h"

#include "app/TrainCommands.h"
#include "import/NimbyBinaryUtils.h"
#include "import/NimbyImportCommon.h"
#include "import/NimbyRouteRemapper.h"
#include "import/NimbyTimetableBinaryParser.h"

#include <algorithm>
#include <tuple>
#include <numeric>
#include <limits>
#include <unordered_set>

namespace topodia::import {
namespace {

using namespace topodia::core;
using namespace topodia::app;
using binary::kMaxTimeSeconds;

std::string defaultPaletteColor(std::size_t idx) {
    static constexpr const char* kPalette[] = {
        "#0066CC", "#D9381E", "#008B45", "#8E44AD",
        "#D97706", "#0E7490", "#BE185D", "#374151"
    };
    return kPalette[idx % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

}  // namespace

void NimbySaveTimetableImporter::parseTimetablePayload(
    const uint8_t* raw,
    std::size_t size,
    NimbyRawTimetableBundle& outBundle) {
    NimbyTimetableBinaryParser::parseTimetablePayload(raw, size, outBundle);
}

NimbyTimetableImportPlan NimbySaveTimetableImporter::buildTimetablePlan(
    const ProjectDocument& doc,
    const RailwayNetwork& effectiveNetwork,
    const NimbyRawTimetableBundle& bundle,
    const NimbyTimetableImportOptions& options,
    const std::unordered_map<std::string, std::string>& trainTypeOverrides,
    const std::unordered_map<std::string, bool>& selectionOverrides,
    const NimbyTrackCorridorIndex* corridorIndex) {
    NimbyTimetableImportPlan plan;
    plan.totalParsedLines = bundle.lineTimetables.size();
    if (!options.importTimetables || bundle.lineTimetables.empty()) {
        return plan;
    }

    // 1. 整理 ScheduleAssignment 与颜色关联（无方向假设：按引用该 Line 的排班容器获取车辆数与候补色彩）
    std::unordered_map<std::string, int> trainCountByScheduleId;
    std::unordered_map<std::string, std::string> fallbackColorByLineId;
    std::unordered_set<std::string> dispatchedLineIds;
    std::unordered_set<std::string> dispatchedSchedIds;
    for (const auto& a : bundle.assignments) {
        trainCountByScheduleId[a.scheduleId] = a.trainCount;
        if (a.trainCount > 0) {
            dispatchedSchedIds.insert(a.scheduleId);
            for (const auto& lid : a.lineIds) {
                dispatchedLineIds.insert(lid);
                if (auto cit = bundle.scheduleColorHexById.find(a.scheduleId);
                    cit != bundle.scheduleColorHexById.end() && !cit->second.empty()) {
                    fallbackColorByLineId.emplace(lid, cit->second);
                }
            }
        }
    }
    for (const auto& grp : bundle.operatingGroups) {
        const int tc =
            trainCountByScheduleId.count(grp.scheduleId) ? trainCountByScheduleId[grp.scheduleId] : 0;
        const bool isSelfDef =
            (grp.entries.size() == 1 && !grp.primaryDurationLineId.empty() &&
             grp.entries[0].lineId == grp.primaryDurationLineId);
        if (tc <= 0 && (isSelfDef || grp.entries.size() <= 1)) {
            continue;
        }
        auto cit = bundle.scheduleColorHexById.find(grp.scheduleId);
        for (const auto& ent : grp.entries) {
            if (!ent.lineId.empty()) {
                dispatchedLineIds.insert(ent.lineId);
                if (cit != bundle.scheduleColorHexById.end() && !cit->second.empty()) {
                    fallbackColorByLineId.emplace(ent.lineId, cit->second);
                }
            }
            for (const auto& child : ent.stackedEntries) {
                if (!child.lineId.empty()) {
                    dispatchedLineIds.insert(child.lineId);
                }
            }
        }
    }

    const bool anyDispatchedInSave = !dispatchedLineIds.empty() || !dispatchedSchedIds.empty();

    std::unordered_map<std::string, std::size_t> lineIdxByLineId;
    std::unordered_map<std::string, int64_t> cycleSecByLineId;
    std::unordered_map<std::string, std::string> existingTypeColorByName;
    for (const auto& [_, tt] : doc.trainTypes) {
        if (!tt.name.empty()) {
            existingTypeColorByName[tt.name] = tt.color;
        }
    }

    // 2. 逐条解析、拓扑拆趟并重映射到有效路网
    SegmentRouteCache segCache;
    plan.items.reserve(bundle.lineTimetables.size());
    for (std::size_t ri = 0; ri < bundle.lineTimetables.size(); ++ri) {
        NimbyImportProgress::checkpoint("规划运行线", ri, bundle.lineTimetables.size());
        const auto& rawLine = bundle.lineTimetables[ri];
        if (rawLine.stops.size() < 2) {
            continue;  // 结构过滤：少于 2 站的基地/停放线不构成本线运行区间
        }

        NimbyPlannedTimetableLine item;
        item.rawIndex = ri;
        item.scheduleId = rawLine.scheduleId;
        item.lineId = rawLine.lineId;
        item.name = rawLine.name;
        item.code = rawLine.code;
        item.rawStopCount = static_cast<int>(rawLine.stops.size());
        item.cycleSeconds = rawLine.cycleSeconds;
        item.hasScheduledDispatches =
            (!rawLine.lineId.empty() && dispatchedLineIds.count(rawLine.lineId) > 0) ||
            (dispatchedSchedIds.count(rawLine.scheduleId) > 0);

        // 目标列车种别：优先使用 GUI 覆盖名，否则默认用运行线自身名称
        if (auto ovIt = trainTypeOverrides.find(rawLine.scheduleId);
            ovIt != trainTypeOverrides.end() && !trimAscii(ovIt->second).empty()) {
            item.targetTrainTypeName = trimAscii(ovIt->second);
        } else {
            item.targetTrainTypeName = rawLine.name;
        }
        if (auto ctIt = existingTypeColorByName.find(item.targetTrainTypeName);
            ctIt != existingTypeColorByName.end() && !ctIt->second.empty()) {
            item.targetTrainTypeColor = ctIt->second;
        } else if (!rawLine.colorHex.empty()) {
            item.targetTrainTypeColor = rawLine.colorHex;
        } else if (!rawLine.lineId.empty() && fallbackColorByLineId.count(rawLine.lineId) > 0) {
            item.targetTrainTypeColor = fallbackColorByLineId[rawLine.lineId];
        } else {
            item.targetTrainTypeColor = defaultPaletteColor(plan.items.size());
        }

        // 将停站 ID 映射至有效路网，并合并连续重复站点（透传主停靠站台与显式 Waypoint 轨道 ID）
        std::vector<ResolvedInputStop> resolvedStops;
        resolvedStops.reserve(rawLine.stops.size());
        std::vector<uint64_t> pendingViaTrackIds;
        int missingStationCount = 0;
        std::string firstMissingId;
        for (std::size_t rawStopIdx = 0; rawStopIdx < rawLine.stops.size(); ++rawStopIdx) {
            const auto& rs = rawLine.stops[rawStopIdx];
            const StationID sid = makeStableStationId(rs.stationNimbyId);
            const Station* st = effectiveNetwork.getStation(sid);
            if (!st) {
                ++missingStationCount;
                if (firstMissingId.empty()) {
                    firstMissingId = rs.stationNimbyId;
                }
                continue;
            }
            if (st->isSignalBox()) {
                pendingViaTrackIds.insert(pendingViaTrackIds.end(),
                                          rs.viaTrackIdsFromPrev.begin(),
                                          rs.viaTrackIdsFromPrev.end());
                continue;
            }
            if (!resolvedStops.empty() && resolvedStops.back().stationId == sid) {
                resolvedStops.back().departureSec =
                    std::max(resolvedStops.back().departureSec, rs.departureSec);
                if (resolvedStops.back().primaryPlatformTrackId == 0 &&
                    rs.primaryPlatformTrackId != 0) {
                    resolvedStops.back().primaryPlatformTrackId = rs.primaryPlatformTrackId;
                }
                if (!pendingViaTrackIds.empty()) {
                    resolvedStops.back().viaTrackIdsFromPrev.insert(
                        resolvedStops.back().viaTrackIdsFromPrev.end(),
                        pendingViaTrackIds.begin(), pendingViaTrackIds.end());
                    pendingViaTrackIds.clear();
                }
                if (!rs.viaTrackIdsFromPrev.empty()) {
                    resolvedStops.back().viaTrackIdsFromPrev.insert(
                        resolvedStops.back().viaTrackIdsFromPrev.end(),
                        rs.viaTrackIdsFromPrev.begin(), rs.viaTrackIdsFromPrev.end());
                }
                continue;
            }
            std::vector<uint64_t> viaIds = std::move(pendingViaTrackIds);
            pendingViaTrackIds.clear();
            viaIds.insert(viaIds.end(), rs.viaTrackIdsFromPrev.begin(),
                          rs.viaTrackIdsFromPrev.end());
            resolvedStops.push_back(ResolvedInputStop{
                sid, st->name.empty() ? sid : st->name, rs.arrivalSec, rs.departureSec,
                static_cast<int>(rawStopIdx), rs.primaryPlatformTrackId, std::move(viaIds)});
        }
        item.matchedStopCount = static_cast<int>(resolvedStops.size());

        if (missingStationCount > 0 || resolvedStops.size() < 2) {
            item.topologyKind = NimbyLineTopologyKind::Incomplete;
            item.routeValid = false;
            item.statusText = (resolvedStops.size() < 2)
                                  ? "有效停站不足 2 站（已跳过）"
                                  : ("路网缺失 " + std::to_string(missingStationCount) + " 站（如 " +
                                     firstMissingId + "）");
            plan.items.push_back(std::move(item));
            continue;
        }

        bool hasSimTimings = (rawLine.cycleSeconds > 0);
        for (const auto& st : resolvedStops) {
            if (st.arrivalSec > 0 || st.departureSec > 0) {
                hasSimTimings = true;
                break;
            }
        }
        item.hasSimulatedTimings = hasSimTimings;

        const int64_t lineBaseDepSec = resolvedStops.front().departureSec;
        const TurnbackSplitResult splitRes = NimbyRouteRemapper::splitStopsAtTurnbacks(
            std::move(resolvedStops), rawLine.cycleSeconds, options.splitRoundTripsAtTurnback);
        item.topologyKind = splitRes.topologyKind;

        bool allLegsRoutable = true;
        std::string failMsg;
        bool anyDirFallback = false;
        for (std::size_t li = 0; li < splitRes.legStopSlices.size(); ++li) {
            NimbyPlannedRouteLeg leg;
            const int64_t legOffset = std::max<int64_t>(
                0, splitRes.legStopSlices[li].front().departureSec - lineBaseDepSec);
            if (!NimbyRouteRemapper::buildLegRouteAndSchedule(
                    effectiveNetwork, splitRes.legStopSlices[li],
                    options.allowIgnoreDirectionFallback, hasSimTimings,
                    static_cast<int>(li), legOffset, segCache, leg, failMsg, corridorIndex)) {
                allLegsRoutable = false;
                break;
            }
            if (leg.usedDirectionFallback) {
                anyDirFallback = true;
            }
            item.legs.push_back(std::move(leg));
        }

        item.routeValid = allLegsRoutable && !item.legs.empty();
        if (!item.routeValid) {
            item.legs.clear();
            item.topologyKind = NimbyLineTopologyKind::Incomplete;
            item.statusText = failMsg;
        } else if (!item.hasSimulatedTimings) {
            item.statusText = anyDirFallback
                                  ? "存档无模拟耗时(全0 · 含方向回退)"
                                  : options.createTemplateTrains
                                        ? "存档无模拟耗时(全0 · 仅可导骨架模板)"
                                        : "存档无模拟耗时（导入后需补填时刻）";
            ++plan.routableLineCount;
        } else {
            item.statusText = anyDirFallback ? "已重映射（含方向回退）" : "路网精确重映射";
            ++plan.routableLineCount;
        }

        // 默认选中策略：仅当具备模拟时刻表时才参与默认勾选（有排班配车时仅默认选中带排班运行线）；无耗时全 0 线默认跳过，允许用户手动勾选导出路径模板
        bool defaultSel = item.routeValid && item.hasSimulatedTimings &&
                          (!anyDispatchedInSave || item.hasScheduledDispatches);
        if (auto selIt = selectionOverrides.find(rawLine.scheduleId);
            selIt != selectionOverrides.end()) {
            defaultSel = selIt->second && item.routeValid;
        }
        item.selectedForImport = defaultSel;

        const std::size_t planIdx = plan.items.size();
        if (!rawLine.lineId.empty()) {
            lineIdxByLineId[rawLine.lineId] = planIdx;
            cycleSecByLineId[rawLine.lineId] = rawLine.cycleSeconds;
        }
        plan.items.push_back(std::move(item));
    }

    // 3. 依据 OperatingGroup 与 AssignmentRecord 展开全天派车时刻（支持星期掩码与 3 种间隔模式）
    if (options.expandScheduledDispatches) {
        auto matchesDay = [&](uint8_t daysMask) -> bool {
            if (options.operatingDayBit < 0 || options.operatingDayBit > 6) {
                return daysMask != 0;
            }
            return (daysMask & static_cast<uint8_t>(1U << options.operatingDayBit)) != 0;
        };

        for (const auto& grp : bundle.operatingGroups) {
            const int assignedCount = trainCountByScheduleId.count(grp.scheduleId)
                                          ? trainCountByScheduleId[grp.scheduleId]
                                          : 0;
            const bool isSelfDef =
                (grp.entries.size() == 1 && !grp.primaryDurationLineId.empty() &&
                 grp.entries[0].lineId == grp.primaryDurationLineId);
            if (assignedCount <= 0 && (isSelfDef || grp.entries.size() <= 1)) {
                continue;
            }
            const int K = std::max(1, assignedCount);

            // 按父指令顺序定位每条指令的上界时刻（针对 repeatIsMax 自动填满循环时段）
            std::vector<int64_t> parentNextTimes(grp.entries.size(), 86400);
            for (std::size_t ei = 0; ei < grp.entries.size(); ++ei) {
                for (std::size_t ej = ei + 1; ej < grp.entries.size(); ++ej) {
                    if (matchesDay(grp.entries[ej].daysMask) &&
                        grp.entries[ej].timeSeconds > grp.entries[ei].timeSeconds) {
                        parentNextTimes[ei] = grp.entries[ej].timeSeconds;
                        break;
                    }
                }
            }

            for (std::size_t pi = 0; pi < grp.entries.size(); ++pi) {
                auto processOneEntry = [&](const NimbyRawOperatingEntry& ent,
                                           int entryIndex,
                                           int stackedIndex,
                                           int64_t windowEnd) {
                    if (!matchesDay(ent.daysMask)) return;
                    auto lineIt = lineIdxByLineId.find(ent.lineId);
                    if (lineIt == lineIdxByLineId.end()) return;
                    auto& plannedLine = plan.items[lineIt->second];
                    if (!plannedLine.routeValid || plannedLine.legs.empty()) return;

                    const int64_t lineCycle =
                        std::max<int64_t>(0, plannedLine.cycleSeconds);
                    int64_t shiftStepSec = 0;
                    if (ent.offsetGroupIndex >= 0 &&
                        ent.offsetGroupIndex < static_cast<int>(grp.distributions.size())) {
                        const auto& dist =
                            grp.distributions[static_cast<std::size_t>(ent.offsetGroupIndex)];
                        if (dist.mode == 0) {
                            shiftStepSec = dist.fixedIntervalSeconds;
                        } else if (dist.mode == 2) {
                            shiftStepSec = (K > 0) ? (dist.manualDurationSeconds / K) : 0;
                        } else if (dist.mode == 4) {
                            int64_t refCyc = lineCycle;
                            if (!dist.durationLineId.empty() &&
                                cycleSecByLineId.count(dist.durationLineId) > 0) {
                                refCyc = cycleSecByLineId[dist.durationLineId];
                            }
                            shiftStepSec = (K > 0) ? (refCyc / K) : 0;
                        }
                    }

                    // 依据 timingEvent 换算对应整趟运行的发车基准时刻 t0
                    int64_t anchorRelOffset = 0;
                    if (ent.timingEvent == 0 || ent.timingEvent == 4) {
                        anchorRelOffset = lineCycle;
                    }
                    const int64_t baseRunStart =
                        std::max<int64_t>(0, ent.timeSeconds - anchorRelOffset);

                    const int shiftCount = (shiftStepSec > 0) ? K : 1;
                    for (int s = 0; s < shiftCount; ++s) {
                        const int64_t tShift0 = baseRunStart + static_cast<int64_t>(s) * shiftStepSec;
                        int reps = 1;
                        if (ent.repeatCount.has_value() && *ent.repeatCount > 0) {
                            reps = *ent.repeatCount;
                        } else if (ent.repeatIsMax && lineCycle >= 60) {
                            const int64_t span = std::max<int64_t>(0, windowEnd - tShift0);
                            reps = static_cast<int>(1 + span / lineCycle);
                        }
                        reps = std::clamp(reps, 1, options.maxDispatchesPerLeg);

                        const int64_t stepRepeat = std::max<int64_t>(lineCycle, 1);
                        for (int r = 0; r < reps; ++r) {
                            const int64_t runSec =
                                tShift0 + ((r == 0) ? 0 : static_cast<int64_t>(r) * stepRepeat);
                            if (runSec < 0 || runSec >= kMaxTimeSeconds) break;
                            for (auto& leg : plannedLine.legs) {
                                const int64_t legSec = runSec + leg.legStartOffsetFromLineSec;
                                if (legSec >= 0 && legSec < kMaxTimeSeconds) {
                                    leg.plannedDispatches.push_back(NimbyPlannedDispatch{
                                        legSec, grp.scheduleId, entryIndex, stackedIndex,
                                        ent.orderId, -1});
                                }
                            }
                        }
                    }
                };

                processOneEntry(grp.entries[pi], static_cast<int>(pi), -1, parentNextTimes[pi]);
                for (std::size_t si = 0; si < grp.entries[pi].stackedEntries.size(); ++si) {
                    processOneEntry(grp.entries[pi].stackedEntries[si], static_cast<int>(pi),
                                    static_cast<int>(si), parentNextTimes[pi]);
                }
            }
        }
    }

    // 4. 排序/去重各趟班次并统计新建列车种别、基底模板与派生班次数量
    std::unordered_set<std::string> existingTypeNames;
    for (const auto& [_, tt] : doc.trainTypes) {
        existingTypeNames.insert(tt.name);
    }
    std::unordered_set<std::string> neededNewTypeNames;
    NimbyImportProgress::checkpoint("汇总班次");
    for (auto& item : plan.items) {
        for (auto& leg : item.legs) {
            auto& planned = leg.plannedDispatches;
            std::sort(planned.begin(), planned.end(),
                      [](const NimbyPlannedDispatch& a, const NimbyPlannedDispatch& b) {
                          return std::tie(a.offsetSec, a.operatingGroupId, a.operatingEntryIndex,
                                          a.operatingStackedIndex, a.operatingOrderId) <
                                 std::tie(b.offsetSec, b.operatingGroupId, b.operatingEntryIndex,
                                          b.operatingStackedIndex, b.operatingOrderId);
                      });
            std::vector<NimbyPlannedDispatch> dedupPlanned;
            dedupPlanned.reserve(planned.size());
            for (auto& dp : planned) {
                if (dedupPlanned.empty() || dp.offsetSec - dedupPlanned.back().offsetSec >= 2) {
                    dp.dispatchIndex = static_cast<int>(dedupPlanned.size());
                    dedupPlanned.push_back(std::move(dp));
                    if (static_cast<int>(dedupPlanned.size()) >= options.maxDispatchesPerLeg) {
                        break;
                    }
                }
            }
            planned = std::move(dedupPlanned);
        }

        if (item.selectedForImport && item.routeValid) {
            ++plan.selectedLineCount;
            if (!item.targetTrainTypeName.empty() &&
                existingTypeNames.count(item.targetTrainTypeName) == 0) {
                neededNewTypeNames.insert(item.targetTrainTypeName);
            }
            for (const auto& leg : item.legs) {
                if (options.createTemplateTrains) ++plan.plannedTemplateTrainCount;
                plan.plannedDispatchedTrainCount += plannedRunCount(options, item, leg);
            }
        }
    }
    plan.plannedNewTrainTypeCount = neededNewTypeNames.size();
    return plan;
}

namespace {
// Validate against a lightweight document so cancelled edits never reach the project.
ProjectDocument rangeDocument(const ProjectDocument& doc) {
    ProjectDocument ranges;
    ranges.trainNumberRanges = doc.trainNumberRanges;
    ranges.trainTypes = doc.trainTypes;
    return ranges;
}

std::vector<std::size_t> dispatchOrder(const NimbyPlannedRouteLeg& leg) {
    std::vector<std::size_t> order(leg.dispatchCount());
    std::iota(order.begin(), order.end(), 0);
    auto key = [&](std::size_t i) {
        const auto& d = leg.plannedDispatches[i];
        return std::tie(d.offsetSec, d.operatingGroupId, d.operatingEntryIndex,
                        d.operatingStackedIndex, d.operatingOrderId, d.dispatchIndex);
    };
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) { return key(a) < key(b); });
    return order;
}
}  // namespace

NimbyNumberingAssignmentPlan buildTimetableNumberingPlan(
    const ProjectDocument& doc, const NimbyTimetableImportPlan& timetable,
    const NimbyTimetableImportOptions& options, const NimbyNumberingConfigSet& config) {
    NimbyNumberingAssignmentPlan plan;
    if (!options.importTimetables) return plan;
    auto ranges = rangeDocument(doc);
    auto pending = config.pendingNewRanges;
    while (!pending.empty()) {
        auto it = std::find_if(pending.begin(), pending.end(), [&](const auto& r) {
            return !r.parentRangeId || r.parentRangeId->empty() ||
                   ranges.trainNumberRanges.count(*r.parentRangeId);
        });
        if (it == pending.end()) {
            plan.issues.push_back("新号段缺少父号段或存在循环继承");
            break;
        }
        auto result = CreateTrainNumberRangeCommand(*it).execute(ranges);
        if (!result.success) plan.issues.push_back(result.errorMessage);
        else plan.pendingNewRanges.push_back(*it);
        pending.erase(it);
    }

    auto pool = NimbyTrainIdAllocator::fromDocument(doc);
    for (const auto& line : timetable.items) {
        NimbyImportProgress::checkpoint();
        if (!line.selectedForImport || !line.routeValid) continue;
        for (std::size_t i = 0; i < line.legs.size(); ++i) {
            const auto& leg = line.legs[i];
            const auto key = numberingKey(line, leg);
            auto [it, inserted] = plan.legs.try_emplace(key);
            if (!inserted) {
                plan.issues.push_back("重复行程 " + key);
                continue;
            }
            auto& p = it->second;
            NimbyLegNumberingRule rule;
            if (auto r = config.ruleByLegKey.find(key); r != config.ruleByLegKey.end())
                rule = r->second;
            p.directionLabel = rule.directionGroupLabel.empty()
                ? leg.originStationName + "→" + leg.destStationName : rule.directionGroupLabel;
            p.excluded = rule.excludeFromImport;
            if (p.excluded) continue;
            p.dispatchCount = plannedRunCount(options, line, leg);
            if (!p.dispatchCount) continue;
            const bool expanded = expandsDispatches(options, line, leg);
            plan.totalDispatchCount += p.dispatchCount;
            p.assignedNumbersByDispatchIdx.resize(p.dispatchCount);
            if (!expanded && rule.mode == NimbyLegNumberingMode::KeepOriginal) {
                p.orderedPreviewNumbers.push_back(pool.allocIndependentNumber(line, i));
            } else if (rule.mode == NimbyLegNumberingMode::KeepOriginal) {
                auto base = line.code.empty() ? deriveShortDiaName(
                    line.targetTrainTypeName.empty() ? line.name : line.targetTrainTypeName, {}) : line.code;
                if (line.legs.size() > 1) base += "L" + std::to_string(i + 1);
                for (std::size_t j = 0; j < p.dispatchCount; ++j)
                    p.orderedPreviewNumbers.push_back(pool.allocUniqueTrainNumber(base, int(j + 1)));
            } else {
                TrainNumberRange range;
                if (rule.mode == NimbyLegNumberingMode::AutoSequential) {
                    range.prefix = rule.autoPrefix;
                    range.startNumber = rule.autoStartNumber;
                    range.endNumber = std::numeric_limits<int>::max();
                    range.step = rule.autoStep;
                    range.zeroPadWidth = rule.autoZeroPadWidth;
                    if (range.startNumber < 0 || range.step <= 0) p.issue = "自动编号参数无效";
                } else {
                    auto r = ranges.trainNumberRanges.find(rule.rangeId);
                    if (r == ranges.trainNumberRanges.end() ||
                        (doc.trainNumberRanges.count(rule.rangeId) != 0) !=
                            (rule.mode == NimbyLegNumberingMode::UseExistingRange)) {
                        p.issue = "未找到号段 " + rule.rangeId;
                    } else {
                        range = r->second;
                        p.range = range;
                        p.effectiveTypeId = ranges.getEffectiveNumberRangeTrainTypeId(rule.rangeId);
                    }
                }
                if (!p.issue.empty()) {
                    p.unmatchedDispatchCount = p.dispatchCount;
                    plan.totalUnmatchedCount += p.dispatchCount;
                } else {
                    auto allocation = scanTrainNumbers(range, pool.usedTrainNumbers,
                                                       p.dispatchCount, rule.parity);
                    p.orderedPreviewNumbers = std::move(allocation.numbers);
                    pool.usedTrainNumbers.insert(p.orderedPreviewNumbers.begin(), p.orderedPreviewNumbers.end());
                    p.remainingCapacity = allocation.remainingCapacity;
                    p.shortageCount = allocation.shortageCount;
                    plan.totalShortageCount += p.shortageCount;
                    if (p.shortageCount) p.issue = "不足（缺 " + std::to_string(p.shortageCount) + "）";
                }
            }
            if (!p.issue.empty()) plan.issues.push_back(line.name + " " + p.directionLabel + " " + p.issue);
            auto order = expanded ? dispatchOrder(leg) : std::vector<std::size_t>{0};
            for (std::size_t j = 0; j < p.orderedPreviewNumbers.size(); ++j)
                p.assignedNumbersByDispatchIdx[order[j]] = p.orderedPreviewNumbers[j];
        }
    }
    return plan;
}

NimbyNumberingValidation validateNumberingPlanBeforeCommit(
    const ProjectDocument& doc, const NimbyNumberingAssignmentPlan& plan) {
    NimbyNumberingValidation result;
    result.reasons = plan.issues;
    auto ranges = rangeDocument(doc);
    for (const auto& r : plan.pendingNewRanges) {
        auto check = CreateTrainNumberRangeCommand(r).execute(ranges);
        if (!check.success) result.reasons.push_back(check.errorMessage);
    }
    auto used = NimbyTrainIdAllocator::fromDocument(doc).usedTrainNumbers;
    std::unordered_map<std::string, std::string> owners;
    for (const auto& [key, p] : plan.legs) {
        if (p.excluded) continue;
        auto fail = [&](const std::string& reason) {
            result.reasons.push_back(key + " " + reason);
            result.affectedLegKeys.push_back(key);
        };
        if (p.range) {
            const auto& a = *p.range;
            auto it = ranges.trainNumberRanges.find(a.id);
            if (it == ranges.trainNumberRanges.end()) fail("号段已删除");
            else {
                const auto& b = it->second;
                if (std::tie(a.prefix,a.startNumber,a.endNumber,a.step,a.zeroPadWidth) !=
                    std::tie(b.prefix,b.startNumber,b.endNumber,b.step,b.zeroPadWidth) ||
                    ranges.getEffectiveNumberRangeTrainTypeId(a.id) != p.effectiveTypeId)
                    fail("号段已变更");
            }
        }
        if (p.shortageCount || p.unmatchedDispatchCount ||
            p.assignedNumbersByDispatchIdx.size() != p.dispatchCount ||
            p.orderedPreviewNumbers.size() != p.dispatchCount) fail("班次分号不完整");
        for (const auto& n : p.assignedNumbersByDispatchIdx) {
            if (n.empty()) {
                if (!p.shortageCount && !p.unmatchedDispatchCount) fail("缺少车次号");
                continue;
            }
            if (used.count(n)) {
                result.occupiedNumbers.push_back(n);
                fail("车次号已被占用 " + n);
            }
            auto [owner, inserted] = owners.emplace(n, key);
            if (!inserted) {
                fail("重复车次号 " + n);
                result.affectedLegKeys.push_back(owner->second);
            }
        }
    }
    result.ok = result.reasons.empty() && !plan.totalShortageCount &&
                !plan.totalUnmatchedCount && !plan.totalDuplicateCount;
    return result;
}

void NimbySaveTimetableImporter::appendImportCommands(
    const ProjectDocument& doc,
    const NimbyTimetableImportPlan& plan,
    const NimbyTimetableImportOptions& options,
    MacroCommand& macro,
    int* outTrainTypesCreated,
    int* outTemplatesCreated,
    int* outDispatchedCreated,
    const NimbyNumberingAssignmentPlan* numberingPlan) {
    if (outTrainTypesCreated) *outTrainTypesCreated = 0;
    if (outTemplatesCreated) *outTemplatesCreated = 0;
    if (outDispatchedCreated) *outDispatchedCreated = 0;

    if (!options.importTimetables || plan.selectedLineCount == 0) {
        return;
    }

    if (numberingPlan) {
        if (!validateNumberingPlanBeforeCommit(doc, *numberingPlan).ok) return;
        for (const auto& line : plan.items) {
            if (!line.selectedForImport || !line.routeValid) continue;
            for (const auto& leg : line.legs) {
                auto it = numberingPlan->legs.find(numberingKey(line, leg));
                if (it == numberingPlan->legs.end()) return;
                if (it->second.excluded) continue;
                const auto count = plannedRunCount(options, line, leg);
                if (it->second.dispatchCount != count) return;
            }
        }
        for (const auto& range : numberingPlan->pendingNewRanges)
            macro.addCommand(std::make_unique<CreateTrainNumberRangeCommand>(range));
    }
    auto included = [&](const auto& line) {
        return line.selectedForImport && line.routeValid &&
            std::any_of(line.legs.begin(), line.legs.end(), [&](const auto& leg) {
                return !numberingPlan || !numberingPlan->legs.at(numberingKey(line, leg)).excluded;
            });
    };

    // 1. 构建既有的 TrainType / Train ID / 车次号去重池
    std::unordered_map<std::string, TrainTypeID> typeNameToId;
    std::unordered_set<TrainTypeID> usedTypeIds;
    for (const auto& [ttId, tt] : doc.trainTypes) {
        usedTypeIds.insert(ttId);
        if (!tt.name.empty()) {
            typeNameToId.emplace(tt.name, ttId);
        }
    }

    NimbyTrainIdAllocator trainAlloc = NimbyTrainIdAllocator::fromDocument(doc);

    std::size_t nextTypeSeq = 1;
    int createdTypes = 0;
    int createdTemplates = 0;
    int createdDispatched = 0;

    // 2. 创建需要的列车种别（优先复用同名既有关联种别）
    for (const auto& item : plan.items) {
        NimbyImportProgress::checkpoint();
        if (!included(item)) continue;
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        if (tName.empty() || typeNameToId.count(tName) > 0) continue;

        TrainTypeID newTypeId;
        do {
            newTypeId = "nimby_tt_" + std::to_string(nextTypeSeq++);
        } while (usedTypeIds.count(newTypeId) > 0);
        usedTypeIds.insert(newTypeId);

        TrainType tt;
        tt.id = newTypeId;
        tt.name = tName;
        tt.diaName = deriveShortDiaName(tName, item.code);
        tt.color = item.targetTrainTypeColor.empty() ? std::string("#0066CC")
                                                     : item.targetTrainTypeColor;
        tt.lineStyle = LineStyleEnum::Solid;
        typeNameToId.emplace(tName, newTypeId);
        macro.addCommand(std::make_unique<CreateTrainTypeCommand>(std::move(tt)));
        ++createdTypes;
    }

    // 3. 为每条运行线与各拓扑拆分趟次生成模板列车及全天派生班次
    auto trains = std::make_unique<ImportTrainsCommand>();
    for (const auto& item : plan.items) {
        NimbyImportProgress::checkpoint();
        if (!included(item)) continue;
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        TrainTypeID typeId;
        if (auto it = typeNameToId.find(tName); it != typeNameToId.end()) {
            typeId = it->second;
        } else if (!doc.trainTypes.empty()) {
            typeId = doc.trainTypes.begin()->first;
        }

        std::vector<Train> templates, runs;
        buildPlannedLineTrains(item, typeId, options, trainAlloc, templates, runs,
                               {}, {}, {}, numberingPlan);
        // 独立车次已从临时骨架取得股道，只有保留基底时才需按关联回填。
        if (options.createTemplateTrains) {
            std::unordered_map<TrainID, const Schedule*> schedules;
            for (const auto& tpl : templates) schedules.emplace(tpl.id, &tpl.schedule);
            for (auto& run : runs) {
                if (!run.baseTrainId) continue;
                const auto& source = schedules.at(*run.baseTrainId)->records;
                for (std::size_t i = 0; i < run.schedule.records.size(); ++i)
                    run.schedule.records[i].trackId = source.at(i).trackId;
            }
        }
        createdTemplates += static_cast<int>(templates.size());
        createdDispatched += static_cast<int>(runs.size());
        for (auto& tpl : templates) trains->addTrain(std::move(tpl));
        for (auto& run : runs) trains->addTrain(std::move(run));
    }
    if (createdTemplates || createdDispatched) macro.addCommand(std::move(trains));

    if (outTrainTypesCreated) *outTrainTypesCreated = createdTypes;
    if (outTemplatesCreated) *outTemplatesCreated = createdTemplates;
    if (outDispatchedCreated) *outDispatchedCreated = createdDispatched;
}

}  // namespace topodia::import
