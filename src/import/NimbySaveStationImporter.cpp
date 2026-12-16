#include "import/NimbySaveStationImporter.h"

#include "import/NimbyImportCommon.h"
#include "import/NimbySaveRawParser.h"
#include "import/NimbyStationLayoutPlanner.h"
#include "import/NimbyTrackVoronoiBuilder.h"
#include "import/NimbyZstdCodec.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>

namespace railweave::import {

using namespace railweave::core;
using namespace railweave::app;

std::pair<std::string, std::string> NimbySaveStationImporter::splitStationNameAndAlias(
    const std::string& rawName) {
    return NimbyStationLayoutPlanner::splitStationNameAndAlias(rawName);
}

bool NimbySaveStationImporter::isPlaceholderStationName(const std::string& name) {
    return NimbyStationLayoutPlanner::isPlaceholderStationName(name);
}

StationID NimbySaveStationImporter::makeStableStationId(const std::string& nimbyHexId) {
    return railweave::import::makeStableStationId(nimbyHexId);
}

OperationResult<std::vector<uint8_t>> NimbySaveStationImporter::decompressZstdFrame(
    const uint8_t* data,
    std::size_t size,
    const std::string& extraLibHint) {
    if (!extraLibHint.empty()) {
        setNimbyZstdSearchHint(extraLibHint);
    }
    std::vector<uint8_t> out;
    std::string errMsg;
    if (!railweave::import::decompressZstdFrame(data, size, out, errMsg)) {
        return OperationResult<std::vector<uint8_t>>::fail("ZSTD_DECOMPRESS_FAILED", errMsg);
    }
    return OperationResult<std::vector<uint8_t>>::ok(std::move(out));
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseDecompressedPayload(
    const uint8_t* raw,
    std::size_t size,
    const std::string& saveRelease) {
    return NimbySaveRawParser::parseDecompressedPayload(raw, size, saveRelease);
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseSaveBytes(
    const uint8_t* data,
    std::size_t size,
    const std::string& extraLibHint) {
    return NimbySaveRawParser::parseSaveBytes(data, size, extraLibHint);
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseSaveFile(
    const std::string& filePath,
    const std::string& extraLibHint) {
    return NimbySaveRawParser::parseSaveFile(filePath, extraLibHint);
}

NimbyImportPlan NimbySaveStationImporter::buildImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawStation>& rawStations,
    const NimbyStationImportOptions& options) {
    return NimbyStationLayoutPlanner::buildStationImportPlan(
        doc, activeLayoutId, rawStations, options);
}

NimbyImportPlan NimbySaveStationImporter::buildImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySaveParseResult& parseResult,
    const NimbyStationImportOptions& options) {
    NimbyImportPlan plan = buildImportPlan(doc, activeLayoutId, parseResult.stations, options);
    rebuildPlannedSections(doc, activeLayoutId, parseResult.trackNodes, options, plan,
                           &parseResult.timetables);
    return plan;
}

void NimbySaveStationImporter::rebuildPlannedSections(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const NimbyStationImportOptions& options,
    NimbyImportPlan& plan,
    const NimbyRawTimetableBundle* timetables) {
    NimbyTrackVoronoiBuilder::rebuildPlannedSections(
        doc, activeLayoutId, trackNodes, options, plan, timetables);
}

std::unique_ptr<MacroCommand> NimbySaveStationImporter::buildImportStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    int defaultStationLevel) {
    (void)doc;
    auto macro = std::make_unique<MacroCommand>("由 NIMBY Rails 导入车站");
    const int clampedLvl = std::clamp(
        defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    for (const auto& item : plan.items) {
        if (item.alreadyExists || !item.selectedForImport) {
            continue;
        }
        Station st;
        st.id = item.targetStationId;
        st.name = item.mainName;
        st.shortName = item.shortName;
        const int itemLvl =
            (item.targetLevel >= StationLevelConfig::kMinLevel &&
             item.targetLevel <= StationLevelConfig::kMaxLevel)
                ? item.targetLevel
                : clampedLvl;
        st.level = itemLvl;
        st.kind = StationKind::Station;
        macro->addCommand(std::make_unique<CreateStationCommand>(
            std::move(st), activeLayoutId, item.finalPos));
    }
    return macro;
}

std::unique_ptr<MacroCommand> NimbySaveStationImporter::buildImportCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    const NimbyStationImportOptions& options) {
    const bool hasSectionsToCreate =
        options.importTrackSections && plan.plannedNewSectionEntityCount > 0;
    const bool hasSignalBoxesToCreate =
        options.importTrackSections && plan.plannedSignalBoxCount > 0;
    auto macro = std::make_unique<MacroCommand>(
        (hasSectionsToCreate || hasSignalBoxesToCreate) ? "由 NIMBY Rails 导入车站、信号场与区间"
                                                        : "由 NIMBY Rails 导入车站");
    const int clampedLvl = std::clamp(
        options.defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    // 1. 先创建全部选中的增量新车站
    for (const auto& item : plan.items) {
        if (item.alreadyExists || !item.selectedForImport) {
            continue;
        }
        Station st;
        st.id = item.targetStationId;
        st.name = item.mainName;
        st.shortName = item.shortName;
        const int itemLvl =
            (item.targetLevel >= StationLevelConfig::kMinLevel &&
             item.targetLevel <= StationLevelConfig::kMaxLevel)
                ? item.targetLevel
                : clampedLvl;
        st.level = itemLvl;
        st.kind = StationKind::Station;
        macro->addCommand(std::make_unique<CreateStationCommand>(
            std::move(st), activeLayoutId, item.finalPos));
    }

    // 1b. 创建自动识别到的野外分叉独立信号场
    if (options.importTrackSections) {
        for (const auto& psb : plan.plannedSignalBoxes) {
            if (psb.alreadyExists) continue;
            Station sb;
            sb.id = psb.signalBoxId;
            sb.name = psb.name;
            sb.level = 0;
            sb.kind = StationKind::SignalBox;
            macro->addCommand(std::make_unique<CreateStationCommand>(
                std::move(sb), activeLayoutId, psb.finalPos));
        }
    }

    if (!hasSectionsToCreate) {
        return macro;
    }

    // 2. 解析默认导入目标 SectionNet，并按需在同一个 MacroCommand 中创建多复复线平行 SectionNet
    const auto& net = doc.railwayNetwork;
    const auto [defaultTargetNetId, defaultTargetNetIsDouble] =
        NimbyTrackVoronoiBuilder::resolveImportTargetSectionNet(net);

    auto resolveEdgeNetId = [&](const NimbyPlannedSectionEdge& edge) -> SectionNetID {
        return edge.targetNetId.empty() ? defaultTargetNetId : edge.targetNetId;
    };

    std::unordered_map<StationID, Point2D> positions;
    for (const auto& item : plan.items) positions[item.targetStationId] = item.finalPos;
    for (const auto& box : plan.plannedSignalBoxes) positions[box.signalBoxId] = box.finalPos;
    if (auto layout = doc.networkLayouts.find(activeLayoutId); layout != doc.networkLayouts.end()) {
        for (const auto& [id, sl] : layout->second.stationLayouts) positions[id] = sl.pos;
    }
    std::map<std::pair<StationID, StationID>, std::set<int>> bundles;
    std::set<SectionNetID> netsToCreate;
    for (const auto& edge : plan.plannedSections) {
        if (edge.alreadyConnected || edge.physicalTrackCount <= 0) {
            continue;
        }
        bundles[std::minmax(edge.stationAId, edge.stationBId)].insert(edge.corridorBundleIndex);
        const SectionNetID edgeNetId = resolveEdgeNetId(edge);
        if (net.getSectionNet(edgeNetId) == nullptr) {
            netsToCreate.insert(edgeNetId);
        }
    }
    for (const SectionNetID& newNetId : netsToCreate) {
        SectionNet sn;
        sn.id = newNetId;
        sn.name = NimbyTrackVoronoiBuilder::parallelSectionNetDisplayName(newNetId);
        sn.isDoubleLine = true;
        sn.isDefault = false;
        macro->addCommand(std::make_unique<CreateSectionNetCommand>(std::move(sn)));
    }

    auto isEdgeNetDouble = [&](const SectionNetID& netId) -> bool {
        if (const SectionNet* sn = net.getSectionNet(netId)) {
            return sn->isDoubleLine;
        }
        return (netId == defaultTargetNetId) ? defaultTargetNetIsDouble : true;
    };

    // 3. 创建站间/信号场间物理区间，并记录粗粒度与按平行网细分的有向邻接区间表用于填充信号场联锁
    std::map<std::pair<StationID, StationID>, std::vector<SectionID>> dirSecs;
    std::map<std::tuple<StationID, StationID, SectionNetID>, std::vector<SectionID>> dirSecsByNet;
    for (const auto& psb : plan.plannedSignalBoxes) {
        if (!psb.alreadyExists) continue;
        for (const Section* sec : net.getConnectedSections(psb.signalBoxId)) {
            if (!sec) continue;
            const StationID otherId =
                (sec->startStationId == psb.signalBoxId) ? sec->endStationId : sec->startStationId;
            const SectionNetID secNetId =
                sec->sectionNetId.empty() ? defaultTargetNetId : sec->sectionNetId;
            if (net.canSectionEnterStation(*sec, psb.signalBoxId)) {
                dirSecs[{otherId, psb.signalBoxId}].push_back(sec->id);
                dirSecsByNet[{otherId, psb.signalBoxId, secNetId}].push_back(sec->id);
            }
            if (net.canSectionLeaveStation(*sec, psb.signalBoxId)) {
                dirSecs[{psb.signalBoxId, otherId}].push_back(sec->id);
                dirSecsByNet[{psb.signalBoxId, otherId, secNetId}].push_back(sec->id);
            }
        }
    }

    auto recordCreatedSection = [&](const Section& sec) {
        const SectionNetID secNetId =
            sec.sectionNetId.empty() ? defaultTargetNetId : sec.sectionNetId;
        if (sec.direction == SectionDirection::Bidirectional ||
            sec.direction == SectionDirection::ForwardOnly) {
            dirSecs[{sec.startStationId, sec.endStationId}].push_back(sec.id);
            dirSecsByNet[{sec.startStationId, sec.endStationId, secNetId}].push_back(sec.id);
        }
        if (sec.direction == SectionDirection::Bidirectional ||
            sec.direction == SectionDirection::BackwardOnly) {
            dirSecs[{sec.endStationId, sec.startStationId}].push_back(sec.id);
            dirSecsByNet[{sec.endStationId, sec.startStationId, secNetId}].push_back(sec.id);
        }
    };

    std::unordered_set<SectionID> usedSecIds;
    for (const auto& [secId, _] : net.sections()) {
        usedSecIds.insert(secId);
    }
    std::size_t nextSecSeq = 1;
    auto allocSecId = [&]() -> SectionID {
        SectionID candidate;
        do {
            candidate = "nimby_sec_" + std::to_string(nextSecSeq++);
        } while (usedSecIds.count(candidate) > 0);
        usedSecIds.insert(candidate);
        return candidate;
    };

    const double handedSign =
        (options.doubleTrackHandedness == DoubleTrackHandedness::Left) ? -1.0 : 1.0;

    for (const auto& edge : plan.plannedSections) {
        if (edge.alreadyConnected || edge.physicalTrackCount <= 0) {
            continue;
        }
        const SectionNetID edgeNetId = resolveEdgeNetId(edge);
        const bool edgeNetIsDouble = isEdgeNetDouble(edgeNetId);
        const auto& indices = bundles.at(std::minmax(edge.stationAId, edge.stationBId));
        const auto rank = std::distance(indices.begin(), indices.find(edge.corridorBundleIndex));
        // 束序以屏幕从左到右（竖直时从上到下）为准，束内行车侧仍按区间方向计算。
        const auto a = positions.find(edge.stationAId);
        const auto b = positions.find(edge.stationBId);
        double geoSign = 1.0;
        if (a != positions.end() && b != positions.end()) {
            const double dx = b->second.x - a->second.x;
            const double dy = b->second.y - a->second.y;
            if (dx < -1e-6 || (std::abs(dx) <= 1e-6 && dy < 0.0)) geoSign = -1.0;
        }
        const double bundleCenter = geoSign * NimbyTrackVoronoiBuilder::parallelBundleCenterOffset(
            static_cast<int>(rank), static_cast<int>(indices.size()));
        const std::string baseName = edge.stationAName + " - " + edge.stationBName;
        const std::vector<Point2D> wps =
            options.importTrackWaypoints ? edge.waypoints : std::vector<Point2D>{};

        if (!edgeNetIsDouble || edge.physicalTrackCount == 1) {
            Section sec;
            sec.id = allocSecId();
            sec.name = baseName;
            sec.startStationId = edge.stationAId;
            sec.endStationId = edge.stationBId;
            sec.direction = SectionDirection::Bidirectional;
            sec.sectionNetId = edgeNetId;
            recordCreatedSection(sec);
            macro->addCommand(std::make_unique<CreateSectionCommand>(
                std::move(sec), activeLayoutId, bundleCenter, "#E60033", wps));
            continue;
        }

        const double offMag = 4.0;
        Section fwd;
        fwd.id = allocSecId();
        fwd.name = baseName + " (正向)";
        fwd.startStationId = edge.stationAId;
        fwd.endStationId = edge.stationBId;
        fwd.direction = SectionDirection::ForwardOnly;
        fwd.sectionNetId = edgeNetId;
        recordCreatedSection(fwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(fwd), activeLayoutId, bundleCenter + handedSign * offMag, "#E60033", wps));

        Section bwd;
        bwd.id = allocSecId();
        bwd.name = baseName + " (反向)";
        bwd.startStationId = edge.stationAId;
        bwd.endStationId = edge.stationBId;
        bwd.direction = SectionDirection::BackwardOnly;
        bwd.sectionNetId = edgeNetId;
        recordCreatedSection(bwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(bwd), activeLayoutId, bundleCenter - handedSign * offMag, "#E60033", wps));
    }

    // 4. 为自动识别生成的信号场写入按平行复线网细分的非顺向进路禁止表（SectionTransition）
    for (const auto& psb : plan.plannedSignalBoxes) {
        if (psb.forbiddenNetLegTransitions.empty() && psb.forbiddenLegPairs.empty()) continue;
        Station updatedSb;
        if (const Station* existingSb = net.getStation(psb.signalBoxId)) {
            updatedSb = *existingSb;
        } else {
            updatedSb.id = psb.signalBoxId;
            updatedSb.name = psb.name;
            updatedSb.level = 0;
            updatedSb.kind = StationKind::SignalBox;
        }
        bool addedAny = false;
        auto appendForbiddenLists = [&](const std::vector<SectionID>& inIds,
                                        const std::vector<SectionID>& outIds) {
            for (const SectionID& inSecId : inIds) {
                for (const SectionID& outSecId : outIds) {
                    if (inSecId == outSecId) continue;
                    const SectionTransition tr{inSecId, outSecId};
                    if (std::find(updatedSb.forbiddenTransitions.begin(),
                                  updatedSb.forbiddenTransitions.end(),
                                  tr) == updatedSb.forbiddenTransitions.end()) {
                        updatedSb.forbiddenTransitions.push_back(tr);
                        addedAny = true;
                    }
                }
            }
        };

        if (!psb.forbiddenNetLegTransitions.empty()) {
            for (const auto& fnt : psb.forbiddenNetLegTransitions) {
                const SectionNetID fromNet =
                    fnt.fromNetId.empty() ? defaultTargetNetId : fnt.fromNetId;
                const SectionNetID toNet =
                    fnt.toNetId.empty() ? defaultTargetNetId : fnt.toNetId;
                auto inIt = dirSecsByNet.find({fnt.fromStationId, psb.signalBoxId, fromNet});
                auto outIt = dirSecsByNet.find({psb.signalBoxId, fnt.toStationId, toNet});
                if (inIt == dirSecsByNet.end() || outIt == dirSecsByNet.end()) continue;
                appendForbiddenLists(inIt->second, outIt->second);
            }
        } else {
            for (const auto& [fromLegId, toLegId] : psb.forbiddenLegPairs) {
                auto inIt = dirSecs.find({fromLegId, psb.signalBoxId});
                auto outIt = dirSecs.find({psb.signalBoxId, toLegId});
                if (inIt == dirSecs.end() || outIt == dirSecs.end()) continue;
                appendForbiddenLists(inIt->second, outIt->second);
            }
        }
        if (addedAny) {
            macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updatedSb)));
        }
    }

    return macro;
}

RailwayNetwork NimbySaveStationImporter::buildEffectiveNetworkPreview(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    const NimbyStationImportOptions& options) {
    ProjectDocument tmpDoc = doc;
    auto cmd = buildImportCommand(tmpDoc, activeLayoutId, plan, options);
    if (cmd && cmd->size() > 0) {
        (void)cmd->execute(tmpDoc);
    }
    return tmpDoc.railwayNetwork;
}

}  // namespace railweave::import
