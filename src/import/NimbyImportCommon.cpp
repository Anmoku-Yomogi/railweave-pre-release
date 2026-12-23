#include "import/NimbyImportCommon.h"

#include "app/TrainCommands.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <unordered_map>

namespace railweave::import {

using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::logic;

std::string trimAscii(const std::string& s) {
    std::size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) {
        ++b;
    }
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) {
        --e;
    }
    return s.substr(b, e - b);
}

StationID makeStableStationId(const std::string& nimbyHexId) {
    // 同时去除 ASCII 空白与全角空格 U+3000
    std::string hexPart = trimAscii(nimbyHexId);
    while (hexPart.size() >= 3 &&
           static_cast<unsigned char>(hexPart[0]) == 0xE3 &&
           static_cast<unsigned char>(hexPart[1]) == 0x80 &&
           static_cast<unsigned char>(hexPart[2]) == 0x80) {
        hexPart.erase(0, 3);
        hexPart = trimAscii(hexPart);
    }
    while (hexPart.size() >= 3 &&
           static_cast<unsigned char>(hexPart[hexPart.size() - 3]) == 0xE3 &&
           static_cast<unsigned char>(hexPart[hexPart.size() - 2]) == 0x80 &&
           static_cast<unsigned char>(hexPart[hexPart.size() - 1]) == 0x80) {
        hexPart.resize(hexPart.size() - 3);
        hexPart = trimAscii(hexPart);
    }
    for (char& c : hexPart) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (hexPart.rfind("0x", 0) == 0) {
        hexPart.erase(0, 2);
    }
    if (hexPart.empty()) {
        hexPart = "unknown";
    }
    return "nimby_" + hexPart;
}

std::string deriveShortDiaName(const std::string& name, const std::string& code) {
    const std::string c = trimAscii(code);
    if (!c.empty() && c.size() <= 8) {
        return c;
    }
    const std::string n = trimAscii(name);
    std::string out;
    int chars = 0;
    for (std::size_t i = 0; i < n.size() && chars < 4;) {
        const unsigned char ch = static_cast<unsigned char>(n[i]);
        std::size_t len = 1;
        if ((ch & 0xE0) == 0xC0) len = 2;
        else if ((ch & 0xF0) == 0xE0) len = 3;
        else if ((ch & 0xF8) == 0xF0) len = 4;
        if (i + len > n.size()) break;
        out.append(n, i, len);
        i += len;
        ++chars;
    }
    return out.empty() ? std::string("列车") : out;
}

bool isSectionDirAllowed(const Section& sec, const StationID& from, const StationID& to) {
    if (sec.direction == SectionDirection::Bidirectional) return true;
    if (sec.direction == SectionDirection::ForwardOnly) {
        return sec.startStationId == from && sec.endStationId == to;
    }
    if (sec.direction == SectionDirection::BackwardOnly) {
        return sec.endStationId == from && sec.startStationId == to;
    }
    return false;
}

std::vector<NimbyStopBaseline> buildLegStopBaselines(const NimbyPlannedRouteLeg& leg) {
    std::unordered_map<OccurrenceID, StationID> occToStation;
    occToStation.reserve(leg.route.occurrences.size());
    for (const auto& occ : leg.route.occurrences) {
        occToStation.emplace(occ.occurrenceId, occ.stationId);
    }
    std::vector<NimbyStopBaseline> baselines;
    baselines.reserve(leg.route.anchorOccurrenceIds.size());
    for (std::size_t ai = 0; ai < leg.route.anchorOccurrenceIds.size(); ++ai) {
        const auto& occId = leg.route.anchorOccurrenceIds[ai];
        NimbyStopBaseline b;
        b.occurrenceId = occId;
        if (auto it = occToStation.find(occId); it != occToStation.end()) {
            b.stationId = it->second;
        }
        b.rawStopIndex =
            (ai < leg.anchorRawStopIndices.size()) ? leg.anchorRawStopIndices[ai] : -1;
        b.dwellSec = (ai < leg.anchorDwellsSec.size()) ? leg.anchorDwellsSec[ai] : 0;
        b.runFromPrevSec =
            (ai < leg.anchorRunFromPrevSec.size()) ? leg.anchorRunFromPrevSec[ai] : 0;
        baselines.push_back(std::move(b));
    }
    return baselines;
}

NimbyTrainIdAllocator NimbyTrainIdAllocator::fromDocument(const ProjectDocument& doc) {
    NimbyTrainIdAllocator alloc;
    for (const auto& [trId, tr] : doc.trains) {
        alloc.usedTrainIds.insert(trId);
        if (!tr.isTemplateOnly && !tr.trainNumber.empty()) {
            alloc.usedTrainNumbers.insert(tr.trainNumber);
        }
    }
    return alloc;
}

TrainID NimbyTrainIdAllocator::allocTrainId(const char* prefix) {
    TrainID cand;
    do {
        cand = std::string(prefix) + std::to_string(nextTrainSeq++);
    } while (usedTrainIds.count(cand) > 0);
    usedTrainIds.insert(cand);
    return cand;
}

std::string NimbyTrainIdAllocator::allocUniqueTrainNumber(const std::string& baseCode,
                                                          int seqHint) {
    const std::string trimmed = trimAscii(baseCode);
    const std::string base = trimmed.empty() ? std::string("NB") : trimmed;
    std::string cand = base + "-" + std::to_string(seqHint);
    int retry = 2;
    while (usedTrainNumbers.count(cand) > 0) {
        cand = base + "-" + std::to_string(seqHint) + "_" + std::to_string(retry++);
    }
    usedTrainNumbers.insert(cand);
    return cand;
}

std::string NimbyTrainIdAllocator::allocIndependentNumber(
    const NimbyPlannedTimetableLine& line, std::size_t legIndex) {
    const auto& name = line.targetTrainTypeName.empty() ? line.name : line.targetTrainTypeName;
    auto number = line.code.empty() ? deriveShortDiaName(name, {}) : line.code;
    if (number.empty()) number = "NB";
    if (line.legs.size() > 1) number += " (" + std::to_string(legIndex + 1) + ")";
    if (usedTrainNumbers.insert(number).second) return number;
    return allocUniqueTrainNumber(number, 1);
}

void buildPlannedLineTrains(const NimbyPlannedTimetableLine& item,
                            const TrainTypeID& typeId,
                            const NimbyTimetableImportOptions& options,
                            NimbyTrainIdAllocator& allocator,
                            std::vector<Train>& outTemplates,
                            std::vector<Train>& outRuns,
                            const std::vector<TrainID>& reuseTplIds,
                            const std::vector<TrainID>& reuseRunIds,
                            const std::function<void(TrainRoute&)>& routeTransform,
                            const NimbyNumberingAssignmentPlan* numberingPlan) {
    const std::string tName =
        item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
    const std::string baseCode =
        !item.code.empty() ? item.code : deriveShortDiaName(tName, {});
    std::size_t runReuseCursor = 0;

    for (std::size_t li = 0; li < item.legs.size(); ++li) {
        const auto& leg = item.legs[li];
        const auto* preview = numberingPlan ? &numberingPlan->legs.at(numberingKey(item, leg)) : nullptr;
        if (preview && preview->excluded) continue;
        const std::string legSuffix =
            (item.legs.size() > 1) ? (" (" + std::to_string(li + 1) + ")") : std::string();
        const std::string dirText = preview ? preview->directionLabel : leg.originStationName + "→" + leg.destStationName;

        TrainRoute legRoute = leg.route;
        if (routeTransform) {
            routeTransform(legRoute);
        }
        const auto legBaselines = buildLegStopBaselines(leg);

        Train tpl;
        const bool hasDispatches = expandsDispatches(options, item, leg);
        if (options.createTemplateTrains) {
            tpl.id = (li < reuseTplIds.size() && !reuseTplIds[li].empty())
                         ? reuseTplIds[li] : allocator.allocTrainId("nimby_tpl_");
            tpl.trainNumber = baseCode + legSuffix + "-TPL";
        } else if (!hasDispatches) {
            tpl.id = allocator.allocTrainId("nimby_tr_");
            tpl.trainNumber = preview ? preview->assignedNumbersByDispatchIdx.at(0)
                                      : allocator.allocIndependentNumber(item, li);
        }
        tpl.trainName = item.name + legSuffix;
        tpl.trainTypeId = typeId;
        tpl.directionLabel = dirText;
        tpl.route = legRoute;
        tpl.schedule = leg.baseSchedule;
        tpl.schedule.id = "sched_" + tpl.id;
        tpl.isTemplateOnly = options.createTemplateTrains;
        {
            NimbyTrainSourceMeta meta;
            meta.scheduleId = item.scheduleId;
            meta.lineId = item.lineId;
            meta.legIndex = leg.legIndex;
            if (!leg.plannedDispatches.empty()) {
                meta.operatingGroupId = leg.plannedDispatches.front().operatingGroupId;
            }
            meta.operatingEntryIndex = -1;
            meta.operatingStackedIndex = -1;
            meta.operatingOrderId = 0;
            meta.dispatchIndex = -1;
            meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
            if (!tpl.schedule.records.empty()) {
                meta.importedFirstDeparture = tpl.schedule.records.front().departureTime;
            }
            meta.importedStopBaselines = legBaselines;
            tpl.nimbySource = std::move(meta);
        }

        if (!options.createTemplateTrains && !hasDispatches) {
            outRuns.push_back(std::move(tpl));
            continue;
        }
        if (hasDispatches) {
            const auto& tplBaseSched = tpl.schedule;
            for (std::size_t di = 0; di < leg.dispatchCount(); ++di) {
                const auto& dp = leg.plannedDispatches[di];
                const int64_t offsetSec = dp.offsetSec;
                Train run;
                if (runReuseCursor < reuseRunIds.size()) run.id = reuseRunIds[runReuseCursor];
                ++runReuseCursor;
                if (run.id.empty()) run.id = allocator.allocTrainId("nimby_tr_");
                run.trainNumber = preview ? preview->assignedNumbersByDispatchIdx.at(di)
                                          : allocator.allocUniqueTrainNumber(
                    baseCode + (item.legs.size() > 1 ? ("L" + std::to_string(li + 1)) : ""),
                    static_cast<int>(di + 1));
                run.trainName = item.name + legSuffix;
                run.trainTypeId = typeId;
                run.directionLabel = dirText;
                run.route = legRoute;
                run.schedule.id = "sched_" + run.id;
                run.schedule.records.resize(tplBaseSched.records.size());
                for (std::size_t ri = 0; ri < tplBaseSched.records.size(); ++ri) {
                    const auto& bRec = tplBaseSched.records[ri];
                    auto& cRec = run.schedule.records[ri];
                    cRec.occurrenceId = bRec.occurrenceId;
                    cRec.stationId = bRec.stationId;
                    cRec.stopType = bRec.stopType;
                    cRec.platform = bRec.platform;
                    if (!options.createTemplateTrains) cRec.trackId = bRec.trackId;
                    cRec.arrivalTime =
                        bRec.arrivalTime
                            ? std::optional<ServiceTime>(ServiceTime{
                                  std::max<int64_t>(0, bRec.arrivalTime->seconds + offsetSec)})
                            : std::nullopt;
                    cRec.departureTime =
                        bRec.departureTime
                            ? std::optional<ServiceTime>(ServiceTime{
                                  std::max<int64_t>(0, bRec.departureTime->seconds + offsetSec)})
                            : std::nullopt;
                    TimetableService::normalizeRecord(
                        cRec, ri == 0, ri + 1 == tplBaseSched.records.size());
                }
                run.isTemplateOnly = false;
                if (options.createTemplateTrains) {
                    run.baseTrainId = tpl.id;
                    run.syncWithBase = true;
                    run.baseTimeOffsetSeconds = offsetSec;
                }
                {
                    NimbyTrainSourceMeta meta;
                    meta.scheduleId = item.scheduleId;
                    meta.lineId = item.lineId;
                    meta.legIndex = leg.legIndex;
                    meta.operatingGroupId = dp.operatingGroupId;
                    meta.operatingEntryIndex = dp.operatingEntryIndex;
                    meta.operatingStackedIndex = dp.operatingStackedIndex;
                    meta.operatingOrderId = dp.operatingOrderId;
                    meta.dispatchIndex = dp.dispatchIndex;
                    meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
                    meta.importedFirstDeparture = ServiceTime{std::max<int64_t>(0, offsetSec)};
                    meta.importedStopBaselines = legBaselines;
                    run.nimbySource = std::move(meta);
                }
                outRuns.push_back(std::move(run));
            }
        }
        if (options.createTemplateTrains) outTemplates.push_back(std::move(tpl));
    }
}

void appendPlannedLineTrainCommands(const NimbyPlannedTimetableLine& item,
                                    const TrainTypeID& typeId,
                                    const NimbyTimetableImportOptions& options,
                                    NimbyTrainIdAllocator& allocator,
                                    MacroCommand& macro,
                                    int* outTemplatesCreated,
                                    int* outDispatchedCreated,
                                    const std::function<void(TrainRoute&)>& routeTransform,
                            const NimbyNumberingAssignmentPlan* numberingPlan) {
    std::vector<Train> newTpls;
    std::vector<Train> newRuns;
    buildPlannedLineTrains(item, typeId, options, allocator, newTpls, newRuns, {}, {},
                           routeTransform, numberingPlan);
    for (auto& tpl : newTpls) {
        macro.addCommand(std::make_unique<CreateTrainCommand>(std::move(tpl)));
        if (outTemplatesCreated) ++(*outTemplatesCreated);
    }
    for (auto& run : newRuns) {
        macro.addCommand(std::make_unique<CreateTrainCommand>(std::move(run)));
        if (outDispatchedCreated) ++(*outDispatchedCreated);
    }
}

}  // namespace railweave::import
