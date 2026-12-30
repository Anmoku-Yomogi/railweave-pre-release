#include "import/NimbySaveStationImporter.h"

#include "import/NimbyImportCommon.h"
#include "import/NimbyTopoDiaTagRules.h"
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

namespace topodia::import {

using namespace topodia::core;
using namespace topodia::app;

void NimbyTransitionIndex::record(const Section& sec) {
    const auto& net = sec.sectionNetId.empty() ? defaultNet_ : sec.sectionNetId;
    auto add = [&](const StationID& from, const StationID& to) {
        byPair_[{from, to}].push_back(sec.id);
        byNet_[{from, to, net}].push_back(sec.id);
    };
    if (sec.direction != SectionDirection::BackwardOnly) add(sec.startStationId, sec.endStationId);
    if (sec.direction != SectionDirection::ForwardOnly) add(sec.endStationId, sec.startStationId);
}

void NimbyTransitionIndex::appendRules(
    MacroCommand& macro, Station station,
    const std::vector<std::pair<StationID, StationID>>& pairs,
    const std::vector<NimbyForbiddenNetLegTransition>& fine) const {
    const auto before = station.forbiddenTransitions.size();
    resolveRules(station, pairs, fine);
    if (station.forbiddenTransitions.size() != before)
        macro.addCommand(std::make_unique<ModifyStationCommand>(std::move(station)));
}

void NimbyTransitionIndex::resolveRules(
    Station& station, const std::vector<std::pair<StationID, StationID>>& pairs,
    const std::vector<NimbyForbiddenNetLegTransition>& fine) const {
    auto& rules = station.forbiddenTransitions;
    auto append = [&](const auto& index, const auto& from, const auto& to) {
        const auto in = index.find(from);
        const auto out = index.find(to);
        if (in == index.end() || out == index.end()) return;
        for (const auto& a : in->second) {
            for (const auto& b : out->second) {
                const SectionTransition rule{a, b};
                if (a != b && std::find(rules.begin(), rules.end(), rule) == rules.end()) {
                    rules.push_back(rule);
                }
            }
        }
    };
    if (!fine.empty()) {
        for (const auto& tr : fine) {
            const auto& a = tr.fromNetId.empty() ? defaultNet_ : tr.fromNetId;
            const auto& b = tr.toNetId.empty() ? defaultNet_ : tr.toNetId;
            append(byNet_, std::tie(tr.fromStationId, station.id, a),
                   std::tie(station.id, tr.toStationId, b));
        }
    } else {
        for (const auto& [a, b] : pairs) {
            append(byPair_, std::make_pair(a, station.id), std::make_pair(station.id, b));
        }
    }
}

namespace {

// 一条区间只能挂接一层。仅在需要跨层直通时合并相关层，保留股道 ID 和原层名。
void mergeYardLayers(StationYardLayout& yard, StationLayerID keep, StationLayerID other) {
    if (keep == other) return;
    for (auto& a : yard.attachments) if (a.layerId == other) a.layerId = keep;
    for (auto& t : yard.tracks) if (t.layerId == other) t.layerId = keep;
    const auto name = yard.findLayer(other)->name;
    for (auto& l : yard.layers) if (l.id == keep) l.name += " / " + name;
    yard.layers.erase(std::remove_if(yard.layers.begin(), yard.layers.end(),
        [&](const auto& l) { return l.id == other; }), yard.layers.end());
}

}  // namespace

void NimbySaveStationImporter::bindStationYard(
    Station& st, const NimbyPlannedStationYard& planned,
    const std::vector<std::vector<SectionID>>& sectionIds, RailwayNetwork& preview) {
    auto& yard = st.yard;
    auto banned = [&](const SectionID& in, const SectionID& out) {
        const auto& rules = st.forbiddenTransitions;
        return std::find(rules.begin(), rules.end(), SectionTransition{in, out}) != rules.end();
    };
    std::map<std::size_t, std::vector<std::size_t>> attachments;
    for (const auto& [edge, throat] : planned.throats) {
        for (const auto& id : sectionIds.at(edge)) {
            const auto order = yard.attachments.size();
            attachments[edge].push_back(order);
            yard.attachments.push_back({id, throat.layerId, throat.side, static_cast<int>(order)});
        }
    }
    // 先注册所有咽喉，确保合层时尚未接线的区间也同步更新层 ID。
    for (const auto& [edge, throat] : planned.throats) {
        for (auto index : attachments[edge]) {
            const auto& port = yard.attachments[index];
            const auto& id = port.sectionId;
            for (const auto& trackId : throat.trackIds) {
                const auto* track = yard.findTrack(trackId);
                if (!track || !track->supportsSide(throat.side)) continue;
                // 禁行表约束跨侧直通。同侧物理接入保留给站台换端。
                const bool conflict = std::any_of(yard.links.begin(), yard.links.end(),
                    [&](const auto& link) {
                        return link.trackId == trackId && link.side != throat.side &&
                            (banned(link.sectionId, id) || banned(id, link.sectionId));
                    });
                if (conflict) continue;
                mergeYardLayers(yard, port.layerId, track->layerId);
                yard.links.push_back({id, trackId, throat.side});
            }
        }
    }

    using Side = StationThroatSide;
    using Direction = StationTrackDirection;
    auto supplement = [&](const std::vector<std::size_t>& indices, bool turnback,
                          Direction direction = Direction::Bidirectional) {
        const auto& first = yard.attachments[indices.front()];
        if (!turnback && indices.size() > 1) {
            for (const auto& t : yard.tracks) {
                if (t.id.find("nimby_aux_P") != 0 || t.direction != direction) continue;
                std::vector<std::size_t> missing;
                bool safe = true;
                for (auto i : indices) {
                    const auto& a = yard.attachments[i];
                    bool linked = false;
                    for (const auto& x : yard.links) {
                        if (x.trackId != t.id) continue;
                        linked |= x.sectionId == a.sectionId;
                        if (x.side == a.side) continue;
                        if (banned(x.sectionId, a.sectionId) || banned(a.sectionId, x.sectionId))
                            safe = false;
                    }
                    if (!linked) missing.push_back(i);
                }
                if (!safe) continue;
                for (auto i : missing) {
                    const auto& a = yard.attachments[i];
                    mergeYardLayers(yard, t.layerId, a.layerId);
                    yard.links.push_back({a.sectionId, t.id, a.side});
                }
                return;
            }
        }
        for (auto i : indices) mergeYardLayers(yard, first.layerId, yard.attachments[i].layerId);
        StationTrack track;
        track.direction = direction;
        track.order = static_cast<int>(yard.tracks.size());
        track.layerId = first.layerId;
        track.code = std::string(turnback ? "R" : "P") + std::to_string(track.order + 1);
        track.id = "nimby_aux_" + track.code;
        track.name = turnback ? "折返线" : "通过线";
        track.capabilities = {false, !turnback, turnback, turnback && st.isDepot()};
        if (turnback)
            track.endKind = first.side == Side::Left ? StationTrackEndKind::DeadEndRight
                                                     : StationTrackEndKind::DeadEndLeft;
        for (auto i : indices) {
            const auto& a = yard.attachments[i];
            yard.links.push_back({a.sectionId, track.id, a.side});
        }
        yard.tracks.push_back(std::move(track));
    };

    auto directionFrom = [](Side side) {
        return side == Side::Left ? Direction::LeftToRight : Direction::RightToLeft;
    };
    // 每束复线由导入器创建一进一出，方向按本站咽喉确定，不依赖区间创建顺序。
    auto incoming = [&](std::size_t index) {
        return preview.canSectionEnterStation(*preview.getSection(yard.attachments[index].sectionId), st.id);
    };
    std::set<std::size_t> singleBypassPorts;
    for (const auto& [a, b, physicalTrackCount, oneWay] : planned.bypasses) {
        auto indices = attachments[a];
        if (indices.empty() || attachments[b].empty()) continue;
        if (planned.throats.at(a).side == planned.throats.at(b).side) continue;
        if (oneWay) {
            for (auto i : indices) {
                if (!incoming(i)) continue;
                for (auto j : attachments[b]) {
                    const auto& in = yard.attachments[i].sectionId;
                    const auto& out = yard.attachments[j].sectionId;
                    if (banned(in, out) || !preview.canSectionLeaveStation(*preview.getSection(out), st.id))
                        continue;
                    supplement({i, j}, false, directionFrom(planned.throats.at(a).side));
                }
            }
            continue;
        }
        bool conflict = false;
        for (const auto& i : sectionIds[a]) for (const auto& j : sectionIds[b])
            if (banned(i, j) || banned(j, i)) conflict = true;
        if (conflict) continue;
        if (physicalTrackCount >= 2 && indices.size() == 2 && attachments[b].size() == 2) {
            const auto& other = attachments[b];
            const bool aFirstIn = incoming(indices[0]), bFirstIn = incoming(other[0]);
            if (aFirstIn != incoming(indices[1]) && bFirstIn != incoming(other[1])) {
                supplement({indices[aFirstIn ? 0 : 1], other[bFirstIn ? 1 : 0]}, false,
                           directionFrom(planned.throats.at(a).side));
                supplement({other[bFirstIn ? 0 : 1], indices[aFirstIn ? 1 : 0]}, false,
                           directionFrom(planned.throats.at(b).side));
                continue;
            }
        }
        indices.insert(indices.end(), attachments[b].begin(), attachments[b].end());
        singleBypassPorts.insert(indices.begin(), indices.end());
        supplement(indices, false);
    }

    // 列车所仅允许上面识别出的物理旁路，不推断跨侧通过线。
    // 仅补齐跨侧直通。没有共享站台的同侧邻站或平行束不应凭空互通。
    preview.updateStation(st);
    for (std::size_t i = 0; !st.isDepot() && i < yard.attachments.size(); ++i) {
        const auto& a = yard.attachments[i];
        const auto* in = preview.getSection(a.sectionId);
        if (!in || !preview.canSectionEnterStation(*in, st.id)) continue;
        for (std::size_t j = 0; j < yard.attachments.size(); ++j) {
            const auto& b = yard.attachments[j];
            const auto* out = preview.getSection(b.sectionId);
            if (a.side == b.side || !out || !preview.canSectionLeaveStation(*out, st.id) ||
                banned(a.sectionId, b.sectionId) ||
                preview.isNodeTransitionAllowed(st.id, a.sectionId, b.sectionId, false)) continue;
            // 已有贯通股道或物理通过线仅被信号限向，不能用辅助线补出反向通路。
            if (!preview.getReachableTracks(st.id, a.sectionId, b.sectionId, false, false, true).empty())
                continue;
            const bool split = in->direction != SectionDirection::Bidirectional &&
                               out->direction != SectionDirection::Bidirectional &&
                               !singleBypassPorts.count(i) && !singleBypassPorts.count(j);
            const auto direction = split || banned(b.sectionId, a.sectionId)
                ? directionFrom(a.side) : Direction::Bidirectional;
            supplement({i, j}, false, direction);
            preview.updateStation(st);
        }
    }
    // 仅完全孤立的区间束需要一条尽头折返线，纯通过束保持原有用途。
    for (const auto& [edge, indices] : attachments) {
        if (indices.empty()) continue;
        const auto& ids = sectionIds[edge];
        if (std::none_of(yard.links.begin(), yard.links.end(), [&](const auto& link) {
                return std::find(ids.begin(), ids.end(), link.sectionId) != ids.end();
            })) {
            supplement(indices, true);
            preview.updateStation(st);
        }
    }
    for (std::size_t i = 0; i < yard.attachments.size(); ++i) {
        const auto& id = yard.attachments[i].sectionId;
        const auto* sec = preview.getSection(id);
        if (!sec) continue;
        if ((preview.canSectionEnterStation(*sec, st.id) &&
             preview.getReachableTracks(st.id, id, std::nullopt).empty()) ||
            (preview.canSectionLeaveStation(*sec, st.id) &&
             preview.getReachableTracks(st.id, std::nullopt, id).empty())) {
            supplement({i}, st.isDepot());
            preview.updateStation(st);
        }
    }
}

std::pair<std::string, std::string> NimbySaveStationImporter::splitStationNameAndAlias(
    const std::string& rawName) {
    return NimbyStationLayoutPlanner::splitStationNameAndAlias(rawName);
}

bool NimbySaveStationImporter::isPlaceholderStationName(const std::string& name) {
    return NimbyStationLayoutPlanner::isPlaceholderStationName(name);
}

StationID NimbySaveStationImporter::makeStableStationId(const std::string& nimbyHexId) {
    return topodia::import::makeStableStationId(nimbyHexId);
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
    if (!topodia::import::decompressZstdFrame(data, size, out, errMsg)) {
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
    const NimbyStationImportOptions& options,
    const std::vector<NimbyRawTag>& tags) {
    NimbyImportProgress::checkpoint("规划车站");
    NimbyImportPlan plan = NimbyStationLayoutPlanner::buildStationImportPlan(
        doc, activeLayoutId, rawStations, options);
    for (auto& item : plan.items) {
        if (item.rawIndex < rawStations.size()) {
            item.tagIds = rawStations[item.rawIndex].tagIds;
            if (item.alreadyExists || tags.empty()) continue;
            auto rules = options.applyTopoDiaTags ? evaluateStationTopoDiaTags(tags, item.tagIds)
                                                  : TopoDiaStationTagResult{};
            if (options.customStationTagEvaluator)
                rules = options.customStationTagEvaluator(tags, item.tagIds, rules);
            item.topoDiaTagSummary = rules.summaryText;
            item.isDepotCandidate = rules.asDepotCandidate && !rules.asSignalBox;
            if (rules.asSignalBox) {
                item.targetKind = StationKind::SignalBox;
            } else if (item.isDepotCandidate) {
                item.targetKind = StationKind::Depot;
                item.targetLevel = 0;
            }
            item.hasTagLevel = rules.overrideLevel.has_value();
            if (rules.overrideLevel) item.targetLevel = *rules.overrideLevel;
            if (rules.defaultIgnore && item.selectedForImport) {
                item.selectedForImport = false;
                --plan.selectedImportCount;
            }
        }
    }
    return plan;
}

NimbyImportPlan NimbySaveStationImporter::buildImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySaveParseResult& parseResult,
    const NimbyStationImportOptions& options) {
    NimbyImportPlan plan = buildImportPlan(doc, activeLayoutId, parseResult.stations, options, parseResult.tags);
    rebuildPlannedSections(doc, activeLayoutId, parseResult.trackNodes, options, plan,
                           &parseResult.timetables, &parseResult.signals);
    return plan;
}

void NimbySaveStationImporter::rebuildPlannedSections(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const NimbyStationImportOptions& options,
    NimbyImportPlan& plan,
    const NimbyRawTimetableBundle* timetables,
    const std::vector<NimbyRawTrackSignal>* trackSignals) {
    NimbyTrackVoronoiBuilder::rebuildPlannedSections(
        doc, activeLayoutId, trackNodes, options, plan, timetables, trackSignals);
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
        st.kind = item.targetKind;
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

    const bool importYards = options.importStationYards && options.importTrackSections;
    RailwayNetwork preview;
    if (importYards) preview = doc.railwayNetwork;
    std::unordered_map<StationID, Station> newStations;
    std::vector<StationID> addedIds;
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
        st.kind = item.targetKind;
        if (importYards && !st.isSignalBox() && !item.yard.tracks.empty()) {
            st.yard.layers = item.yard.layers;
            st.yard.tracks = item.yard.tracks;
        }
        if (importYards) preview.addStation(st);
        if (!item.forbiddenLegPairs.empty() || !item.forbiddenNetLegTransitions.empty() ||
            st.hasStationYard()) {
            newStations.emplace(st.id, st);
        }
        addedIds.push_back(st.id);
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
            if (importYards) preview.addStation(sb);
            addedIds.push_back(sb.id);
            macro->addCommand(std::make_unique<CreateStationCommand>(
                std::move(sb), activeLayoutId, psb.finalPos));
        }
    }

    auto appendLabelLayout = [&] {
        if (!options.autoLayoutLabels || addedIds.empty()) return;
        if (doc.railwayNetwork.stations().empty()) addedIds.clear();
        macro->addCommand(std::make_unique<AutoLayoutStationLabelsCommand>(
            activeLayoutId, std::move(addedIds)));
    };
    if (!hasSectionsToCreate) {
        appendLabelLayout();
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
        if (importYards) preview.addSectionNet(sn);
        macro->addCommand(std::make_unique<CreateSectionNetCommand>(std::move(sn)));
    }

    auto isEdgeNetDouble = [&](const SectionNetID& netId) -> bool {
        if (const SectionNet* sn = net.getSectionNet(netId)) {
            return sn->isDoubleLine;
        }
        return (netId == defaultTargetNetId) ? defaultTargetNetIsDouble : true;
    };

    // 3. 记录已建和新增的有向区间。
    NimbyTransitionIndex transitions(defaultTargetNetId);
    for (const auto& [_, sec] : net.sections()) transitions.record(sec);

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

    std::vector<std::vector<SectionID>> sectionIds(plan.plannedSections.size());
    for (std::size_t i = 0; i < plan.plannedSections.size(); ++i) {
        if ((i & 255) == 0) NimbyImportProgress::checkpoint("准备区间", i, plan.plannedSections.size());
        const auto& edge = plan.plannedSections[i];
        if (edge.alreadyConnected || edge.physicalTrackCount <= 0) continue;
        auto record = [&](const Section& sec) {
            transitions.record(sec);
            if (importYards) {
                preview.addSection(sec);
                sectionIds[i].push_back(sec.id);
            }
        };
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
            sec.direction = edge.inferredDirection;
            sec.sectionNetId = edgeNetId;
            record(sec);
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
        record(fwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(fwd), activeLayoutId, bundleCenter + handedSign * offMag, "#E60033", wps));

        Section bwd;
        bwd.id = allocSecId();
        bwd.name = baseName + " (反向)";
        bwd.startStationId = edge.stationAId;
        bwd.endStationId = edge.stationBId;
        bwd.direction = SectionDirection::BackwardOnly;
        bwd.sectionNetId = edgeNetId;
        record(bwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(bwd), activeLayoutId, bundleCenter - handedSign * offMag, "#E60033", wps));
    }

    // 4. 只给新建普通站写入推导进路，保留已有站的人工配置。
    for (const auto& item : plan.items) {
        if (const auto it = newStations.find(item.targetStationId); it != newStations.end()) {
            auto& st = it->second;
            transitions.resolveRules(st, item.forbiddenLegPairs, item.forbiddenNetLegTransitions);
            if (st.hasStationYard())
                bindStationYard(st, item.yard, sectionIds, preview);
            if (!st.forbiddenTransitions.empty() || !st.yard.attachments.empty())
                macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(st)));
        }
    }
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
        transitions.appendRules(*macro, std::move(updatedSb), psb.forbiddenLegPairs,
                                psb.forbiddenNetLegTransitions);
    }

    appendLabelLayout();
    return macro;
}

RailwayNetwork NimbySaveStationImporter::buildEffectiveNetworkPreview(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    const NimbyStationImportOptions& options) {
    NimbyImportProgress::checkpoint("预演有效路网");
    // 构造命令仍从原布局读取既有站坐标。预演只返回路网，无需复制列车、
    // 时刻表或任一布局，也无需为即将丢弃的布局计算标签与平行线偏移。
    auto cmd = buildImportCommand(doc, activeLayoutId, plan, options);
    ProjectDocument tmpDoc;
    tmpDoc.railwayNetwork = doc.railwayNetwork;
    if (cmd && cmd->size() > 0) {
        (void)cmd->execute(tmpDoc);
    }
    return std::move(tmpDoc.railwayNetwork);
}

}  // namespace topodia::import
