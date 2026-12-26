#include "Persistence.h"
#include "Validation.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <utility>

namespace railweave::persistence {

namespace {

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::json;

fs::path pathFromUtf8(const std::string& utf8Path) {
    return fs::u8path(utf8Path);
}

bool copyFileOverwrite(const fs::path& src, const fs::path& dst, std::string& errOut) {
    std::ifstream in(src, std::ios::binary);
    if (!in.is_open()) {
        errOut = "Cannot open source file for backup.";
        return false;
    }
    std::error_code rmEc;
    fs::remove(dst, rmEc);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        errOut = "Cannot open destination backup file for writing.";
        return false;
    }
    if (in.peek() != std::ifstream::traits_type::eof()) {
        out << in.rdbuf();
    }
    out.flush();
    if (in.bad() || !out.good()) {
        errOut = "I/O error while copying backup file.";
        return false;
    }
    return true;
}

void rebalanceOverlappingParallelSectionsOnLoad(ProjectDocument& doc,
                                                double spacing,
                                                double overlapThreshold) {
    for (auto& [lid, nl] : doc.networkLayouts) {
        (void)lid;
        std::map<std::pair<StationID, StationID>, std::vector<SectionID>> groups;
        for (const auto& [secId, scl] : nl.sectionLayouts) {
            if (!scl.visible) continue;
            const Section* sec = doc.railwayNetwork.getSection(secId);
            if (!sec) continue;
            auto pairKey = (sec->startStationId <= sec->endStationId)
                               ? std::make_pair(sec->startStationId, sec->endStationId)
                               : std::make_pair(sec->endStationId, sec->startStationId);
            groups[pairKey].push_back(secId);
        }

        for (auto& [pairKey, peers] : groups) {
            if (peers.size() < 2) continue;
            auto visualOffset = [&](const SectionID& id) {
                const auto* sec = doc.railwayNetwork.getSection(id);
                const double raw = nl.sectionLayouts.at(id).parallelOffset;
                return sec->startStationId == pairKey.first ? raw : -raw;
            };
            std::vector<double> visualOffsets;
            visualOffsets.reserve(peers.size());
            for (const auto& secId : peers) {
                visualOffsets.push_back(visualOffset(secId));
            }
            std::sort(visualOffsets.begin(), visualOffsets.end());
            double minGap = 1e9;
            for (std::size_t i = 1; i < visualOffsets.size(); ++i) {
                minGap = std::min(minGap, visualOffsets[i] - visualOffsets[i - 1]);
            }
            if (minGap >= overlapThreshold) continue;

            // 与命令期重排一致，只有重叠时才按屏幕正向分组、保留网内视觉顺序。
            const auto aPos = nl.stationLayouts.find(pairKey.first);
            const auto bPos = nl.stationLayouts.find(pairKey.second);
            bool reverseNets = false;
            if (aPos != nl.stationLayouts.end() && bPos != nl.stationLayouts.end()) {
                const double dx = bPos->second.pos.x - aPos->second.pos.x;
                reverseNets = dx < -1e-6 || (std::abs(dx) <= 1e-6 && bPos->second.pos.y < aPos->second.pos.y);
            }
            std::sort(peers.begin(), peers.end(), [&](const SectionID& a, const SectionID& b) {
                const auto& na = doc.railwayNetwork.getSection(a)->sectionNetId;
                const auto& nb = doc.railwayNetwork.getSection(b)->sectionNetId;
                if (na != nb) return reverseNets ? na > nb : na < nb;
                const double va = visualOffset(a);
                const double vb = visualOffset(b);
                return va != vb ? va < vb : a < b;
            });

            const std::size_t n = peers.size();
            const double center = static_cast<double>(n - 1) * 0.5;
            for (std::size_t i = 0; i < n; ++i) {
                const Section* sec = doc.railwayNetwork.getSection(peers[i]);
                double desired = (static_cast<double>(i) - center) * spacing;
                if (sec && sec->startStationId != pairKey.first) {
                    desired = -desired;
                }
                nl.sectionLayouts.at(peers[i]).parallelOffset = desired;
            }
        }
    }
}

template <typename MapT>
std::vector<typename MapT::key_type> sortedKeys(const MapT& m) {
    std::vector<typename MapT::key_type> keys;
    keys.reserve(m.size());
    for (const auto& [k, _] : m) {
        keys.push_back(k);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

const char* directionToString(SectionDirection dir) {
    switch (dir) {
        case SectionDirection::Bidirectional: return "Bidirectional";
        case SectionDirection::ForwardOnly: return "ForwardOnly";
        case SectionDirection::BackwardOnly: return "BackwardOnly";
    }
    return "Bidirectional";
}

bool stringToDirection(const std::string& s, SectionDirection& out) {
    if (s == "Bidirectional") { out = SectionDirection::Bidirectional; return true; }
    if (s == "ForwardOnly") { out = SectionDirection::ForwardOnly; return true; }
    if (s == "BackwardOnly") { out = SectionDirection::BackwardOnly; return true; }
    return false;
}

const char* branchSectionTypeToString(DefaultBranchSectionType t) {
    switch (t) {
        case DefaultBranchSectionType::Bidirectional: return "Bidirectional";
        case DefaultBranchSectionType::DoubleTrack: return "DoubleTrack";
        case DefaultBranchSectionType::ForwardOnly: return "ForwardOnly";
        case DefaultBranchSectionType::BackwardOnly: return "BackwardOnly";
    }
    return "Bidirectional";
}

bool stringToBranchSectionType(const std::string& s, DefaultBranchSectionType& out) {
    if (s == "Bidirectional") { out = DefaultBranchSectionType::Bidirectional; return true; }
    if (s == "DoubleTrack") { out = DefaultBranchSectionType::DoubleTrack; return true; }
    if (s == "ForwardOnly") { out = DefaultBranchSectionType::ForwardOnly; return true; }
    if (s == "BackwardOnly") { out = DefaultBranchSectionType::BackwardOnly; return true; }
    return false;
}

const char* traversalToString(TraversalDirection dir) {
    switch (dir) {
        case TraversalDirection::StartToEnd: return "StartToEnd";
        case TraversalDirection::EndToStart: return "EndToStart";
    }
    return "StartToEnd";
}

bool stringToTraversal(const std::string& s, TraversalDirection& out) {
    if (s == "StartToEnd") { out = TraversalDirection::StartToEnd; return true; }
    if (s == "EndToStart") { out = TraversalDirection::EndToStart; return true; }
    return false;
}

const char* lineStyleToString(LineStyleEnum style) {
    switch (style) {
        case LineStyleEnum::Solid: return "Solid";
        case LineStyleEnum::Dashed: return "Dashed";
        case LineStyleEnum::Dotted: return "Dotted";
        case LineStyleEnum::DashDot: return "DashDot";
    }
    return "Solid";
}

bool stringToLineStyle(const std::string& s, LineStyleEnum& out) {
    if (s == "Solid") { out = LineStyleEnum::Solid; return true; }
    if (s == "Dashed") { out = LineStyleEnum::Dashed; return true; }
    if (s == "Dotted") { out = LineStyleEnum::Dotted; return true; }
    if (s == "DashDot") { out = LineStyleEnum::DashDot; return true; }
    return false;
}

const char* stopTypeToString(StopType st) {
    switch (st) {
        case StopType::Stop: return "Stop";
        case StopType::Pass: return "Pass";
        case StopType::None: return "None";
    }
    return "None";
}

bool stringToStopType(const std::string& s, StopType& out) {
    if (s == "Stop") { out = StopType::Stop; return true; }
    if (s == "Pass") { out = StopType::Pass; return true; }
    if (s == "None") { out = StopType::None; return true; }
    return false;
}

const char* policyToString(NewEntityPolicy policy) {
    switch (policy) {
        case NewEntityPolicy::AutoAdd: return "AutoAdd";
        case NewEntityPolicy::ManualAdd: return "ManualAdd";
    }
    return "AutoAdd";
}

bool stringToPolicy(const std::string& s, NewEntityPolicy& out) {
    if (s == "AutoAdd") { out = NewEntityPolicy::AutoAdd; return true; }
    if (s == "ManualAdd") { out = NewEntityPolicy::ManualAdd; return true; }
    return false;
}

const char* stationKindToString(StationKind kind) {
    switch (kind) {
        case StationKind::Station: return "Station";
        case StationKind::SignalBox: return "SignalBox";
        case StationKind::Depot: return "Depot";
    }
    return "Station";
}

bool stringToStationKind(const std::string& s, StationKind& out) {
    if (s == "Station") { out = StationKind::Station; return true; }
    if (s == "SignalBox") { out = StationKind::SignalBox; return true; }
    if (s == "Depot") { out = StationKind::Depot; return true; }
    return false;
}

JsonValue pointToJson(const Point2D& p) {
    JsonObject obj;
    obj["x"] = JsonValue(p.x);
    obj["y"] = JsonValue(p.y);
    return JsonValue(std::move(obj));
}

Point2D jsonToPoint(const JsonValue* v) {
    Point2D p;
    if (!v || !v->isObject()) return p;
    if (const auto* x = v->find("x"); x && x->isNumber()) p.x = x->asDouble();
    if (const auto* y = v->find("y"); y && y->isNumber()) p.y = y->asDouble();
    return p;
}

JsonValue occurrencesToJson(const std::vector<RouteOccurrence>& occs) {
    JsonArray arr;
    arr.reserve(occs.size());
    for (const auto& occ : occs) {
        JsonObject o;
        o["occurrenceId"] = JsonValue(occ.occurrenceId);
        o["stationId"] = JsonValue(occ.stationId);
        arr.push_back(JsonValue(std::move(o)));
    }
    return JsonValue(std::move(arr));
}

std::vector<RouteOccurrence> jsonToOccurrences(const JsonValue* v) {
    std::vector<RouteOccurrence> occs;
    if (!v || !v->isArray()) return occs;
    for (const auto& item : v->asArray()) {
        if (!item.isObject()) continue;
        RouteOccurrence occ;
        if (const auto* oid = item.find("occurrenceId"); oid && oid->isString()) {
            occ.occurrenceId = oid->asString();
        }
        if (const auto* sid = item.find("stationId"); sid && sid->isString()) {
            occ.stationId = sid->asString();
        }
        occs.push_back(std::move(occ));
    }
    return occs;
}

JsonValue stringVecToJson(const std::vector<std::string>& vec) {
    JsonArray arr;
    arr.reserve(vec.size());
    for (const auto& s : vec) {
        arr.push_back(JsonValue(s));
    }
    return JsonValue(std::move(arr));
}

std::vector<std::string> jsonToStringVec(const JsonValue* v) {
    std::vector<std::string> vec;
    if (!v || !v->isArray()) return vec;
    for (const auto& item : v->asArray()) {
        if (item.isString()) {
            vec.push_back(item.asString());
        }
    }
    return vec;
}

std::string getString(const JsonValue& obj, const std::string& key, const std::string& fallback = "") {
    if (const auto* v = obj.find(key); v && v->isString()) {
        return v->asString();
    }
    return fallback;
}

std::optional<std::string> getOptionalString(const JsonValue& obj, const std::string& key) {
    const auto* v = obj.find(key);
    if (!v || v->isNull()) return std::nullopt;
    if (v->isString()) return v->asString();
    return std::nullopt;
}

std::optional<Duration> getOptionalDuration(const JsonValue& obj, const std::string& key) {
    const auto* v = obj.find(key);
    if (!v || v->isNull()) return std::nullopt;
    if (v->isInt()) return Duration{v->asInt()};
    return std::nullopt;
}

std::optional<ServiceTime> getOptionalServiceTime(const JsonValue& obj, const std::string& key) {
    const auto* v = obj.find(key);
    if (!v || v->isNull()) return std::nullopt;
    if (v->isInt()) return ServiceTime{v->asInt()};
    return std::nullopt;
}

OperationResult<void> writeAtomicFile(const std::string& targetPath,
                                      const std::string& content,
                                      bool createBackup) {
    std::error_code ec;
    const fs::path target = pathFromUtf8(targetPath);
    const fs::path parent = target.parent_path();
    if (!parent.empty() && !fs::exists(parent, ec)) {
        if (!fs::create_directories(parent, ec)) {
            return OperationResult<void>::fail("IO_CREATE_DIR_FAILED",
                                               "Failed to create directory: " + parent.u8string());
        }
    }

    const std::string tempPathUtf8 = targetPath + ".tmp";
    const fs::path tempPath = pathFromUtf8(tempPathUtf8);
    {
        std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return OperationResult<void>::fail("IO_OPEN_FAILED",
                                               "Failed to open temp file for writing: " +
                                                   tempPathUtf8);
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(tempPath, ec);
            return OperationResult<void>::fail("IO_WRITE_FAILED",
                                               "Failed while writing temp file: " +
                                                   tempPathUtf8);
        }
    }

    if (createBackup && fs::exists(target, ec)) {
        const std::string backupPathUtf8 = targetPath + ".bak";
        const fs::path backupPath = pathFromUtf8(backupPathUtf8);
        std::string copyErr;
        if (!copyFileOverwrite(target, backupPath, copyErr)) {
            fs::remove(tempPath, ec);
            return OperationResult<void>::fail("IO_BACKUP_FAILED",
                                               "Failed to create backup file: " +
                                                   backupPathUtf8 + " (" + copyErr + ")");
        }
    }

    fs::rename(tempPath, target, ec);
    if (ec) {
        // 部分文件系统下 rename 不直接覆盖已存在目标，尝试移除后重命名
        std::error_code rmEc;
        if (fs::exists(target, rmEc)) {
            fs::remove(target, rmEc);
            ec.clear();
            fs::rename(tempPath, target, ec);
        }
        if (ec) {
            return OperationResult<void>::fail("IO_RENAME_FAILED",
                                               "Failed to finalize saved file: " + ec.message());
        }
    }

    return OperationResult<void>::ok();
}

// 向量保留原始顺序（含 order 相同的项），避免 Free 版重排站台分组。
void writeStationYard(JsonObject& obj, const Station& st) {
    const auto& y = st.yard;
    if (y.isConfigured() || !y.layers.empty() || !y.attachments.empty() || !y.links.empty()) {
        JsonArray layers, tracks, attachments, links;
        for (const auto& l : y.layers)
            layers.emplace_back(JsonObject{{"id", l.id}, {"name", l.name}, {"order", l.order}, {"notes", l.notes}});
        for (const auto& t : y.tracks) {
            const auto& c = t.capabilities;
            JsonObject caps{{"canStopPassenger", c.canStopPassenger}, {"canPassThrough", c.canPassThrough},
                            {"canTurnback", c.canTurnback}, {"canStoreTrain", c.canStoreTrain}};
            tracks.emplace_back(JsonObject{{"id", t.id}, {"layerId", t.layerId}, {"code", t.code},
                {"name", t.name}, {"order", t.order}, {"capabilities", std::move(caps)},
                {"direction", static_cast<int>(t.direction)}, {"endKind", static_cast<int>(t.endKind)}});
        }
        for (const auto& a : y.attachments)
            attachments.emplace_back(JsonObject{{"sectionId", a.sectionId}, {"layerId", a.layerId},
                {"side", static_cast<int>(a.side)}, {"order", a.order}});
        for (const auto& l : y.links)
            links.emplace_back(JsonObject{{"sectionId", l.sectionId}, {"trackId", l.trackId},
                {"side", static_cast<int>(l.side)}});
        obj["yard"] = JsonObject{{"layers", std::move(layers)}, {"tracks", std::move(tracks)},
            {"attachments", std::move(attachments)}, {"links", std::move(links)}};
    }
    if (!st.platformAppearances.empty()) {
        JsonArray platforms;
        for (const auto& p : st.platformAppearances)
            platforms.emplace_back(JsonObject{{"id", p.id}, {"name", p.name}, {"layerId", p.layerId},
                {"kind", static_cast<int>(p.kind)}, {"trackIds", stringVecToJson(p.trackIds)}, {"order", p.order}});
        obj["platformAppearances"] = std::move(platforms);
    }
}

void readStationYard(const JsonValue& obj, Station& st) {
    auto array = [](const JsonValue& parent, const char* key) -> const JsonArray& {
        static const JsonArray empty;
        auto* v = parent.find(key);
        return v && v->isArray() ? v->asArray() : empty;
    };
    auto number = [](const JsonValue& item, const char* key, int fallback = 0) {
        auto* v = item.find(key);
        return v && v->isInt() ? static_cast<int>(v->asInt()) : fallback;
    };
    if (const auto* y = obj.find("yard"); y && y->isObject()) {
        for (const auto& l : array(*y, "layers"))
            st.yard.layers.push_back({getString(l, "id"), getString(l, "name"), number(l, "order"), getString(l, "notes")});
        for (const auto& t : array(*y, "tracks")) {
            StationTrack track;
            track.id = getString(t, "id");
            track.layerId = getString(t, "layerId");
            track.code = getString(t, "code");
            track.name = getString(t, "name");
            track.order = number(t, "order");
            track.direction = static_cast<StationTrackDirection>(number(t, "direction"));
            track.endKind = static_cast<StationTrackEndKind>(number(t, "endKind"));
            if (auto* c = t.find("capabilities"); c && c->isObject()) {
                auto flag = [&](const char* key, bool fallback = false) {
                    auto* v = c->find(key);
                    return v && v->isBool() ? v->asBool() : fallback;
                };
                track.capabilities = {flag("canStopPassenger", true), flag("canPassThrough"),
                                      flag("canTurnback"), flag("canStoreTrain")};
            }
            st.yard.tracks.push_back(std::move(track));
        }
        for (const auto& a : array(*y, "attachments"))
            st.yard.attachments.push_back({getString(a, "sectionId"), getString(a, "layerId"),
                static_cast<StationThroatSide>(number(a, "side")), number(a, "order")});
        for (const auto& l : array(*y, "links"))
            st.yard.links.push_back({getString(l, "sectionId"), getString(l, "trackId"),
                static_cast<StationThroatSide>(number(l, "side"))});
    }
    for (const auto& p : array(obj, "platformAppearances"))
        st.platformAppearances.push_back({getString(p, "id"), getString(p, "name"), getString(p, "layerId"),
            static_cast<StationPlatformKind>(number(p, "kind", 1)), jsonToStringVec(p.find("trackIds")), number(p, "order")});
}

}  // namespace

// ============================================================================
// ProjectWriter
// ============================================================================

JsonValue ProjectWriter::toJson(const ProjectDocument& doc) {
    JsonObject root;
    root["schemaVersion"] = JsonValue(static_cast<int64_t>(doc.schemaVersion));

    // 1. RailwayNetwork
    const auto& net = doc.railwayNetwork;
    JsonObject netObj;

    JsonArray levelNamesArr;
    for (const auto& name : net.stationLevelConfig().levelNames) {
        levelNamesArr.push_back(JsonValue(name));
    }
    netObj["stationLevelConfig"] = JsonValue(std::move(levelNamesArr));

    JsonArray netsArr;
    for (const auto& id : sortedKeys(net.sectionNets())) {
        const auto& sn = net.sectionNets().at(id);
        JsonObject o;
        o["id"] = JsonValue(sn.id);
        o["name"] = JsonValue(sn.name);
        o["isDoubleLine"] = JsonValue(sn.isDoubleLine);
        o["isDefault"] = JsonValue(sn.isDefault);
        netsArr.push_back(JsonValue(std::move(o)));
    }
    netObj["sectionNets"] = JsonValue(std::move(netsArr));

    JsonArray stationsArr;
    for (const auto& id : sortedKeys(net.stations())) {
        const auto& st = net.stations().at(id);
        JsonObject o;
        o["id"] = JsonValue(st.id);
        o["name"] = JsonValue(st.name);
        o["shortName"] = JsonValue(st.shortName);
        o["level"] = JsonValue(static_cast<int64_t>(st.level));
        o["notes"] = JsonValue(st.notes);
        o["kind"] = JsonValue(stationKindToString(st.kind));
        writeStationYard(o, st);
        if (st.depotDataJson && !st.depotDataJson->empty()) {
            JsonValue depotObj;
            std::string parseErr;
            if (JsonValue::parse(*st.depotDataJson, depotObj, parseErr) && depotObj.isObject()) {
                o["depotData"] = std::move(depotObj);
            }
        }
        if (!st.forbiddenTransitions.empty()) {
            std::vector<SectionTransition> sortedTrans = st.forbiddenTransitions;
            std::sort(sortedTrans.begin(), sortedTrans.end(),
                      [](const SectionTransition& a, const SectionTransition& b) {
                          if (a.fromSectionId != b.fromSectionId) {
                              return a.fromSectionId < b.fromSectionId;
                          }
                          return a.toSectionId < b.toSectionId;
                      });
            JsonArray ftArr;
            ftArr.reserve(sortedTrans.size());
            for (const auto& t : sortedTrans) {
                JsonObject to;
                to["from"] = JsonValue(t.fromSectionId);
                to["to"] = JsonValue(t.toSectionId);
                ftArr.push_back(JsonValue(std::move(to)));
            }
            o["forbiddenTransitions"] = JsonValue(std::move(ftArr));
        }
        stationsArr.push_back(JsonValue(std::move(o)));
    }
    netObj["stations"] = JsonValue(std::move(stationsArr));

    JsonArray sectionsArr;
    for (const auto& id : sortedKeys(net.sections())) {
        const auto& sec = net.sections().at(id);
        JsonObject o;
        o["id"] = JsonValue(sec.id);
        o["name"] = JsonValue(sec.name);
        o["startStationId"] = JsonValue(sec.startStationId);
        o["endStationId"] = JsonValue(sec.endStationId);
        o["baseRunTime"] = sec.baseRunTime ? JsonValue(sec.baseRunTime->seconds) : JsonValue(nullptr);
        o["direction"] = JsonValue(directionToString(sec.direction));
        o["sectionNetId"] = JsonValue(sec.sectionNetId);
        o["minHeadway"] = sec.minHeadway ? JsonValue(sec.minHeadway->seconds) : JsonValue(nullptr);
        sectionsArr.push_back(JsonValue(std::move(o)));
    }
    netObj["sections"] = JsonValue(std::move(sectionsArr));

    JsonArray linesArr;
    for (const auto& id : sortedKeys(net.lines())) {
        const auto& line = net.lines().at(id);
        JsonObject o;
        o["id"] = JsonValue(line.id);
        o["name"] = JsonValue(line.name);
        o["stationIds"] = stringVecToJson(line.stationIds);
        o["sectionIds"] = stringVecToJson(line.sectionIds);
        o["parentLineId"] = line.parentLineId ? JsonValue(*line.parentLineId) : JsonValue(nullptr);
        if (!line.reverseSectionIds.empty()) {
            JsonArray revArr;
            revArr.reserve(line.reverseSectionIds.size());
            for (const auto& rs : line.reverseSectionIds) {
                revArr.push_back(rs ? JsonValue(*rs) : JsonValue(nullptr));
            }
            o["reverseSectionIds"] = JsonValue(std::move(revArr));
        }
        linesArr.push_back(JsonValue(std::move(o)));
    }
    netObj["lines"] = JsonValue(std::move(linesArr));

    root["railwayNetwork"] = JsonValue(std::move(netObj));

    // 2. TrainTypes
    JsonArray trainTypesArr;
    for (const auto& id : sortedKeys(doc.trainTypes)) {
        const auto& tt = doc.trainTypes.at(id);
        JsonObject o;
        o["id"] = JsonValue(tt.id);
        o["name"] = JsonValue(tt.name);
        o["diaName"] = JsonValue(tt.diaName);
        o["parentTypeId"] = tt.parentTypeId ? JsonValue(*tt.parentTypeId) : JsonValue(nullptr);
        o["level"] = JsonValue(static_cast<int64_t>(tt.level));
        o["defaultStopLevel"] = JsonValue(static_cast<int64_t>(tt.defaultStopLevel));
        o["runTimeFactor"] = JsonValue(tt.runTimeFactor);
        o["color"] = JsonValue(tt.color);
        o["lineStyle"] = JsonValue(lineStyleToString(tt.lineStyle));
        trainTypesArr.push_back(JsonValue(std::move(o)));
    }
    root["trainTypes"] = JsonValue(std::move(trainTypesArr));

    // 3. Trains
    JsonArray trainsArr;
    for (const auto& id : sortedKeys(doc.trains)) {
        const auto& tr = doc.trains.at(id);
        JsonObject o;
        o["id"] = JsonValue(tr.id);
        o["trainNumber"] = JsonValue(tr.trainNumber);
        o["trainName"] = JsonValue(tr.trainName);
        o["trainTypeId"] = JsonValue(tr.trainTypeId);
        o["formation"] = JsonValue(tr.formation);
        o["directionLabel"] = JsonValue(tr.directionLabel);
        if (tr.isTemplateOnly) o["isTemplateOnly"] = JsonValue(true);
        if (tr.baseTrainId) o["baseTrainId"] = JsonValue(*tr.baseTrainId);
        if (tr.syncWithBase) o["syncWithBase"] = JsonValue(true);
        if (tr.baseTimeOffsetSeconds != 0) {
            o["baseTimeOffsetSeconds"] = JsonValue(tr.baseTimeOffsetSeconds);
        }
        if (tr.nimbySource.has_value()) {
            const auto& ns = *tr.nimbySource;
            JsonObject nsObj;
            nsObj["scheduleId"] = JsonValue(ns.scheduleId);
            if (!ns.lineId.empty()) nsObj["lineId"] = JsonValue(ns.lineId);
            if (ns.legIndex != 0) {
                nsObj["legIndex"] = JsonValue(static_cast<int64_t>(ns.legIndex));
            }
            if (!ns.operatingGroupId.empty()) {
                nsObj["operatingGroupId"] = JsonValue(ns.operatingGroupId);
            }
            if (ns.operatingEntryIndex != -1) {
                nsObj["operatingEntryIndex"] =
                    JsonValue(static_cast<int64_t>(ns.operatingEntryIndex));
            }
            if (ns.operatingStackedIndex != -1) {
                nsObj["operatingStackedIndex"] =
                    JsonValue(static_cast<int64_t>(ns.operatingStackedIndex));
            }
            if (ns.operatingOrderId != 0) {
                nsObj["operatingOrderId"] = JsonValue(ns.operatingOrderId);
            }
            if (ns.dispatchIndex != -1) {
                nsObj["dispatchIndex"] = JsonValue(static_cast<int64_t>(ns.dispatchIndex));
            }
            if (ns.importedTemplateCycleSec != 0) {
                nsObj["importedTemplateCycleSec"] = JsonValue(ns.importedTemplateCycleSec);
            }
            if (ns.importedFirstDeparture) {
                nsObj["importedFirstDeparture"] = JsonValue(ns.importedFirstDeparture->seconds);
            }
            if (!ns.importedStopBaselines.empty()) {
                JsonArray blArr;
                blArr.reserve(ns.importedStopBaselines.size());
                for (const auto& b : ns.importedStopBaselines) {
                    JsonObject bo;
                    bo["occurrenceId"] = JsonValue(b.occurrenceId);
                    bo["stationId"] = JsonValue(b.stationId);
                    bo["rawStopIndex"] = JsonValue(static_cast<int64_t>(b.rawStopIndex));
                    bo["dwellSec"] = JsonValue(b.dwellSec);
                    bo["runFromPrevSec"] = JsonValue(b.runFromPrevSec);
                    blArr.push_back(JsonValue(std::move(bo)));
                }
                nsObj["importedStopBaselines"] = JsonValue(std::move(blArr));
            }
            o["nimbySource"] = JsonValue(std::move(nsObj));
        }

        JsonObject routeObj;
        routeObj["occurrences"] = occurrencesToJson(tr.route.occurrences);
        routeObj["sectionIds"] = stringVecToJson(tr.route.sectionIds);
        JsonArray dirsArr;
        for (const auto& d : tr.route.directions) {
            dirsArr.push_back(JsonValue(traversalToString(d)));
        }
        routeObj["directions"] = JsonValue(std::move(dirsArr));
        if (!tr.route.anchorOccurrenceIds.empty()) {
            routeObj["anchorOccurrenceIds"] = stringVecToJson(tr.route.anchorOccurrenceIds);
        }
        o["route"] = JsonValue(std::move(routeObj));

        JsonObject schedObj;
        schedObj["id"] = JsonValue(tr.schedule.id);
        JsonArray recsArr;
        for (const auto& rec : tr.schedule.records) {
            JsonObject ro;
            ro["occurrenceId"] = JsonValue(rec.occurrenceId);
            ro["stationId"] = JsonValue(rec.stationId);
            ro["arrivalTime"] = rec.arrivalTime ? JsonValue(rec.arrivalTime->seconds) : JsonValue(nullptr);
            ro["departureTime"] =
                rec.departureTime ? JsonValue(rec.departureTime->seconds) : JsonValue(nullptr);
            ro["stopType"] = JsonValue(stopTypeToString(rec.stopType));
            ro["platform"] = JsonValue(rec.platform);
            if (rec.trackId && !rec.trackId->empty()) ro["trackId"] = *rec.trackId;
            recsArr.push_back(JsonValue(std::move(ro)));
        }
        schedObj["records"] = JsonValue(std::move(recsArr));
        o["schedule"] = JsonValue(std::move(schedObj));

        trainsArr.push_back(JsonValue(std::move(o)));
    }
    root["trains"] = JsonValue(std::move(trainsArr));

    // 4. NetworkLayouts
    JsonArray layoutsArr;
    for (const auto& id : sortedKeys(doc.networkLayouts)) {
        const auto& nl = doc.networkLayouts.at(id);
        JsonObject o;
        o["id"] = JsonValue(nl.id);
        o["name"] = JsonValue(nl.name);
        o["newEntityPolicy"] = JsonValue(policyToString(nl.newEntityPolicy));

        JsonObject cfg;
        cfg["minX"] = JsonValue(nl.layoutConfig.minX);
        cfg["minY"] = JsonValue(nl.layoutConfig.minY);
        cfg["maxX"] = JsonValue(nl.layoutConfig.maxX);
        cfg["maxY"] = JsonValue(nl.layoutConfig.maxY);
        cfg["defaultZoom"] = JsonValue(nl.layoutConfig.defaultZoom);
        cfg["showGrid"] = JsonValue(nl.layoutConfig.showGrid);
        cfg["gridSize"] = JsonValue(nl.layoutConfig.gridSize);
        cfg["snapToGrid"] = JsonValue(nl.layoutConfig.snapToGrid);
        cfg["scrollX"] = JsonValue(nl.layoutConfig.scrollX);
        cfg["scrollY"] = JsonValue(nl.layoutConfig.scrollY);
        o["layoutConfig"] = JsonValue(std::move(cfg));

        JsonArray stLayouts;
        for (const auto& stId : sortedKeys(nl.stationLayouts)) {
            const auto& sl = nl.stationLayouts.at(stId);
            JsonObject slo;
            slo["stationId"] = JsonValue(sl.stationId);
            slo["pos"] = pointToJson(sl.pos);
            slo["labelOffset"] = pointToJson(sl.labelOffset);
            slo["visible"] = JsonValue(sl.visible);
            if (sl.locked) {
                slo["locked"] = JsonValue(true);
            }
            stLayouts.push_back(JsonValue(std::move(slo)));
        }
        o["stationLayouts"] = JsonValue(std::move(stLayouts));

        JsonArray secLayouts;
        for (const auto& secId : sortedKeys(nl.sectionLayouts)) {
            const auto& scl = nl.sectionLayouts.at(secId);
            JsonObject sclo;
            sclo["sectionId"] = JsonValue(scl.sectionId);
            if (!scl.waypoints.empty()) {
                JsonArray wps;
                for (const auto& wp : scl.waypoints) {
                    wps.push_back(pointToJson(wp));
                }
                sclo["waypoints"] = JsonValue(std::move(wps));
            }
            sclo["parallelOffset"] = JsonValue(scl.parallelOffset);
            sclo["color"] = JsonValue(scl.color);
            sclo["visible"] = JsonValue(scl.visible);
            secLayouts.push_back(JsonValue(std::move(sclo)));
        }
        o["sectionLayouts"] = JsonValue(std::move(secLayouts));

        JsonArray lineLayouts;
        for (const auto& lineId : sortedKeys(nl.lineLayouts)) {
            const auto& ll = nl.lineLayouts.at(lineId);
            JsonObject llo;
            llo["lineId"] = JsonValue(ll.lineId);
            llo["color"] = JsonValue(ll.color);
            llo["width"] = JsonValue(ll.width);
            llo["visible"] = JsonValue(ll.visible);
            llo["useParentColor"] = JsonValue(ll.useParentColor);
            lineLayouts.push_back(JsonValue(std::move(llo)));
        }
        o["lineLayouts"] = JsonValue(std::move(lineLayouts));

        layoutsArr.push_back(JsonValue(std::move(o)));
    }
    root["networkLayouts"] = JsonValue(std::move(layoutsArr));

    // 5. DiagramConfigs
    JsonArray diagsArr;
    for (const auto& id : sortedKeys(doc.diagramConfigs)) {
        const auto& dc = doc.diagramConfigs.at(id);
        JsonObject o;
        o["id"] = JsonValue(dc.id);
        o["name"] = JsonValue(dc.name);

        JsonObject drObj;
        drObj["occurrences"] = occurrencesToJson(dc.diagramRoute.occurrences);
        drObj["sectionIds"] = stringVecToJson(dc.diagramRoute.sectionIds);
        o["diagramRoute"] = JsonValue(std::move(drObj));

        o["timeStart"] = JsonValue(dc.timeStart.seconds);
        o["timeEnd"] = JsonValue(dc.timeEnd.seconds);

        JsonObject vs;
        vs["zoomX"] = JsonValue(dc.viewState.zoomX);
        vs["zoomY"] = JsonValue(dc.viewState.zoomY);
        vs["scrollX"] = JsonValue(dc.viewState.scrollX);
        vs["scrollY"] = JsonValue(dc.viewState.scrollY);
        o["viewState"] = JsonValue(std::move(vs));

        diagsArr.push_back(JsonValue(std::move(o)));
    }
    root["diagramConfigs"] = JsonValue(std::move(diagsArr));

    // 6. TrainNumberRanges
    JsonArray nrArr;
    for (const auto& id : sortedKeys(doc.trainNumberRanges)) {
        const auto& nr = doc.trainNumberRanges.at(id);
        JsonObject o;
        o["id"] = JsonValue(nr.id);
        o["parentRangeId"] =
            nr.parentRangeId ? JsonValue(*nr.parentRangeId) : JsonValue(nullptr);
        o["label"] = JsonValue(nr.label);
        o["prefix"] = JsonValue(nr.prefix);
        o["startNumber"] = JsonValue(static_cast<int64_t>(nr.startNumber));
        o["endNumber"] = JsonValue(static_cast<int64_t>(nr.endNumber));
        o["step"] = JsonValue(static_cast<int64_t>(nr.step));
        o["zeroPadWidth"] = JsonValue(static_cast<int64_t>(nr.zeroPadWidth));
        o["defaultTrainTypeId"] =
            nr.defaultTrainTypeId ? JsonValue(*nr.defaultTrainTypeId) : JsonValue(nullptr);
        nrArr.push_back(JsonValue(std::move(o)));
    }
    root["trainNumberRanges"] = JsonValue(std::move(nrArr));

    // 7. EditorDefaults
    JsonObject edObj;
    edObj["defaultBranchSectionType"] =
        JsonValue(branchSectionTypeToString(doc.editorDefaults.defaultBranchSectionType));
    edObj["defaultNewStationLevel"] = JsonValue(static_cast<int64_t>(
        std::clamp(doc.editorDefaults.defaultNewStationLevel, StationLevelConfig::kMinLevel,
                   StationLevelConfig::kMaxLevel)));
    edObj["allowSignalBoxTurnback"] = JsonValue(doc.editorDefaults.allowSignalBoxTurnback);
    root["editorDefaults"] = JsonValue(std::move(edObj));

    // 8. NimbySyncBinding
    if (!doc.nimbySyncBinding.isEmpty()) {
        const auto& nb = doc.nimbySyncBinding;
        JsonObject nbObj;
        if (!nb.boundSavePath.empty()) nbObj["boundSavePath"] = JsonValue(nb.boundSavePath);
        if (nb.autoWatchSave) nbObj["autoWatchSave"] = JsonValue(true);
        if (!nb.lastSaveRelease.empty()) nbObj["lastSaveRelease"] = JsonValue(nb.lastSaveRelease);
        if (!nb.lastSyncFingerprint.empty()) {
            nbObj["lastSyncFingerprint"] = JsonValue(nb.lastSyncFingerprint);
        }
        if (!nb.ignoredNimbyScheduleIds.empty()) {
            nbObj["ignoredNimbyScheduleIds"] = stringVecToJson(nb.ignoredNimbyScheduleIds);
        }
        root["nimbySyncBinding"] = JsonValue(std::move(nbObj));
    }

    return JsonValue(std::move(root));
}

OperationResult<std::string> ProjectWriter::serializeToString(const ProjectDocument& doc, int indent) {
    return OperationResult<std::string>::ok(toJson(doc).dump(indent));
}

OperationResult<void> ProjectWriter::saveToFile(const ProjectDocument& doc,
                                                const std::string& filePath,
                                                bool createBackup) {
    if (filePath.empty()) {
        return OperationResult<void>::fail("INVALID_PATH", "Target file path cannot be empty.");
    }
    auto serialized = serializeToString(doc, 2);
    if (!serialized.success) {
        return OperationResult<void>::fail(serialized.errorCode, serialized.errorMessage);
    }
    return writeAtomicFile(filePath, serialized.value, createBackup);
}

std::string ProjectWriter::recoveryFilePath(const std::string& projectFilePath) {
    return projectFilePath + ".tdrecovery";
}

OperationResult<void> ProjectWriter::saveRecoverySnapshot(const ProjectDocument& doc,
                                                          const std::string& projectFilePath) {
    if (projectFilePath.empty()) {
        return OperationResult<void>::fail("INVALID_PATH", "Project file path cannot be empty.");
    }
    auto serialized = serializeToString(doc, 2);
    if (!serialized.success) {
        return OperationResult<void>::fail(serialized.errorCode, serialized.errorMessage);
    }
    return writeAtomicFile(recoveryFilePath(projectFilePath), serialized.value, false);
}

bool ProjectWriter::hasRecoverySnapshot(const std::string& projectFilePath) {
    if (projectFilePath.empty()) return false;
    std::error_code ec;
    return fs::exists(pathFromUtf8(recoveryFilePath(projectFilePath)), ec);
}

OperationResult<void> ProjectWriter::removeRecoverySnapshot(const std::string& projectFilePath) {
    if (projectFilePath.empty()) {
        return OperationResult<void>::ok();
    }
    std::error_code ec;
    fs::remove(pathFromUtf8(recoveryFilePath(projectFilePath)), ec);
    if (ec) {
        return OperationResult<void>::fail("IO_REMOVE_FAILED",
                                           "Failed to remove recovery file: " + ec.message());
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// ProjectParser
// ============================================================================

OperationResult<int> ProjectParser::migrateJsonIfNeeded(JsonValue& root) {
    if (!root.isObject()) {
        return OperationResult<int>::fail("INVALID_ROOT", "Project JSON root must be an object.");
    }
    const JsonValue* verVal = root.find("schemaVersion");
    if (!verVal || !verVal->isInt()) {
        return OperationResult<int>::fail("MISSING_SCHEMA_VERSION",
                                          "Missing or non-integer 'schemaVersion' field.");
    }

    const int version = static_cast<int>(verVal->asInt());
    if (version < kMinSupportedSchemaVersion) {
        return OperationResult<int>::fail(
            "UNSUPPORTED_OLD_SCHEMA",
            "Schema version " + std::to_string(version) + " is no longer supported.");
    }
    if (version > kCurrentSchemaVersion) {
        return OperationResult<int>::fail(
            "UNSUPPORTED_FUTURE_SCHEMA",
            "Schema version " + std::to_string(version) +
                " was created by a newer version of TopoDia.");
    }

    // 预留逐级向后兼容迁移入口：
    // while (curVersion < kCurrentSchemaVersion) { ... }
    return OperationResult<int>::ok(version);
}

OperationResult<LoadResult> ProjectParser::parseFromString(const std::string& jsonText,
                                                           bool runValidation) {
    JsonValue root;
    std::string parseErr;
    if (!JsonValue::parse(jsonText, root, parseErr)) {
        return OperationResult<LoadResult>::fail("JSON_PARSE_ERROR", parseErr);
    }

    auto verRes = migrateJsonIfNeeded(root);
    if (!verRes.success) {
        return OperationResult<LoadResult>::fail(verRes.errorCode, verRes.errorMessage);
    }

    LoadResult result;
    result.originalSchemaVersion = verRes.value;
    result.migrated = (verRes.value != kCurrentSchemaVersion);
    result.document.schemaVersion = kCurrentSchemaVersion;

    // 1. 解析 RailwayNetwork
    const JsonValue* netVal = root.find("railwayNetwork");
    if (!netVal || !netVal->isObject()) {
        return OperationResult<LoadResult>::fail("MISSING_RAILWAY_NETWORK",
                                                 "Missing 'railwayNetwork' object in project file.");
    }

    StationLevelConfig levelCfg;
    if (const auto* cfgArr = netVal->find("stationLevelConfig"); cfgArr && cfgArr->isArray()) {
        const auto& arr = cfgArr->asArray();
        for (std::size_t i = 0; i < arr.size() && i < levelCfg.levelNames.size(); ++i) {
            if (arr[i].isString()) {
                levelCfg.levelNames[i] = arr[i].asString();
            }
        }
    }

    std::unordered_map<SectionNetID, SectionNet> sectionNets;
    if (const auto* snArr = netVal->find("sectionNets"); snArr && snArr->isArray()) {
        for (const auto& item : snArr->asArray()) {
            if (!item.isObject()) continue;
            SectionNet sn;
            sn.id = getString(item, "id");
            sn.name = getString(item, "name");
            if (const auto* dbl = item.find("isDoubleLine"); dbl && dbl->isBool()) {
                sn.isDoubleLine = dbl->asBool();
            }
            if (const auto* def = item.find("isDefault"); def && def->isBool()) {
                sn.isDefault = def->asBool();
            }
            sectionNets[sn.id] = std::move(sn);
        }
    }

    std::unordered_map<StationID, Station> stations;
    if (const auto* stArr = netVal->find("stations"); stArr && stArr->isArray()) {
        for (const auto& item : stArr->asArray()) {
            if (!item.isObject()) continue;
            Station st;
            st.id = getString(item, "id");
            st.name = getString(item, "name");
            st.shortName = getString(item, "shortName");
            if (const auto* lvl = item.find("level"); lvl && lvl->isInt()) {
                st.level = static_cast<int>(lvl->asInt());
            }
            st.notes = getString(item, "notes");
            readStationYard(item, st);
            if (const auto* ddVal = item.find("depotData"); ddVal && ddVal->isObject()) {
                st.depotDataJson = ddVal->dump(0);
            }
            if (const auto* kVal = item.find("kind"); kVal && kVal->isString()) {
                StationKind kind = StationKind::Station;
                if (!stringToStationKind(kVal->asString(), kind)) {
                    return OperationResult<LoadResult>::fail(
                        "INVALID_STATION_KIND",
                        "Invalid StationKind in station: " + st.id);
                }
                st.kind = kind;
            }
            if (const auto* ftVal = item.find("forbiddenTransitions"); ftVal && ftVal->isArray()) {
                for (const auto& ftItem : ftVal->asArray()) {
                    if (!ftItem.isObject()) continue;
                    SectionTransition tr;
                    tr.fromSectionId = getString(ftItem, "from");
                    tr.toSectionId = getString(ftItem, "to");
                    if (tr.fromSectionId.empty() || tr.toSectionId.empty()) continue;
                    if (std::find(st.forbiddenTransitions.begin(), st.forbiddenTransitions.end(), tr) ==
                        st.forbiddenTransitions.end()) {
                        st.forbiddenTransitions.push_back(std::move(tr));
                    }
                }
            }
            stations[st.id] = std::move(st);
        }
    }

    std::unordered_map<SectionID, Section> sections;
    if (const auto* secArr = netVal->find("sections"); secArr && secArr->isArray()) {
        for (const auto& item : secArr->asArray()) {
            if (!item.isObject()) continue;
            Section sec;
            sec.id = getString(item, "id");
            sec.name = getString(item, "name");
            sec.startStationId = getString(item, "startStationId");
            sec.endStationId = getString(item, "endStationId");
            sec.baseRunTime = getOptionalDuration(item, "baseRunTime");
            SectionDirection dir = SectionDirection::Bidirectional;
            if (!stringToDirection(getString(item, "direction", "Bidirectional"), dir)) {
                return OperationResult<LoadResult>::fail("INVALID_SECTION_DIRECTION",
                                                         "Invalid SectionDirection in section: " + sec.id);
            }
            sec.direction = dir;
            sec.sectionNetId = getString(item, "sectionNetId");
            sec.minHeadway = getOptionalDuration(item, "minHeadway");
            sections[sec.id] = std::move(sec);
        }
    }

    std::unordered_map<LineID, Line> lines;
    if (const auto* linesArr = netVal->find("lines"); linesArr && linesArr->isArray()) {
        for (const auto& item : linesArr->asArray()) {
            if (!item.isObject()) continue;
            Line line;
            line.id = getString(item, "id");
            line.name = getString(item, "name");
            line.stationIds = jsonToStringVec(item.find("stationIds"));
            line.sectionIds = jsonToStringVec(item.find("sectionIds"));
            line.parentLineId = getOptionalString(item, "parentLineId");
            if (const auto* revArr = item.find("reverseSectionIds"); revArr && revArr->isArray()) {
                line.reverseSectionIds.reserve(revArr->asArray().size());
                for (const auto& rv : revArr->asArray()) {
                    if (rv.isString() && !rv.asString().empty()) {
                        line.reverseSectionIds.emplace_back(rv.asString());
                    } else {
                        line.reverseSectionIds.emplace_back(std::nullopt);
                    }
                }
            }
            lines[line.id] = std::move(line);
        }
    }

    result.document.railwayNetwork.loadRawState(std::move(stations), std::move(sections),
                                                std::move(sectionNets), std::move(lines),
                                                std::move(levelCfg));

    // 2. 解析 TrainTypes
    if (const auto* ttArr = root.find("trainTypes"); ttArr && ttArr->isArray()) {
        for (const auto& item : ttArr->asArray()) {
            if (!item.isObject()) continue;
            TrainType tt;
            tt.id = getString(item, "id");
            tt.name = getString(item, "name");
            tt.diaName = getString(item, "diaName");
            tt.parentTypeId = getOptionalString(item, "parentTypeId");
            if (const auto* lvl = item.find("level"); lvl && lvl->isInt()) {
                tt.level = static_cast<int>(lvl->asInt());
            }
            if (const auto* dsl = item.find("defaultStopLevel"); dsl && dsl->isInt()) {
                tt.defaultStopLevel = static_cast<int>(dsl->asInt());
            }
            if (const auto* rtf = item.find("runTimeFactor"); rtf && rtf->isNumber()) {
                tt.runTimeFactor = rtf->asDouble();
            }
            tt.color = getString(item, "color", "#000000");
            LineStyleEnum ls = LineStyleEnum::Solid;
            if (!stringToLineStyle(getString(item, "lineStyle", "Solid"), ls)) {
                return OperationResult<LoadResult>::fail("INVALID_LINE_STYLE",
                                                         "Invalid LineStyleEnum in TrainType: " + tt.id);
            }
            tt.lineStyle = ls;
            result.document.trainTypes[tt.id] = std::move(tt);
        }
    }

    // 3. 解析 Trains
    if (const auto* trArr = root.find("trains"); trArr && trArr->isArray()) {
        for (const auto& item : trArr->asArray()) {
            if (!item.isObject()) continue;
            Train tr;
            tr.id = getString(item, "id");
            tr.trainNumber = getString(item, "trainNumber");
            tr.trainName = getString(item, "trainName");
            tr.trainTypeId = getString(item, "trainTypeId");
            tr.formation = getString(item, "formation");
            tr.directionLabel = getString(item, "directionLabel");
            if (const auto* v = item.find("isTemplateOnly"); v && v->isBool()) {
                tr.isTemplateOnly = v->asBool();
            }
            if (const auto* v = item.find("baseTrainId"); v && v->isString() && !v->asString().empty()) {
                tr.baseTrainId = v->asString();
            }
            if (const auto* v = item.find("syncWithBase"); v && v->isBool()) {
                tr.syncWithBase = v->asBool();
            }
            if (const auto* v = item.find("baseTimeOffsetSeconds"); v && v->isInt()) {
                tr.baseTimeOffsetSeconds = v->asInt();
            }
            if (const auto* nsVal = item.find("nimbySource"); nsVal && nsVal->isObject()) {
                NimbyTrainSourceMeta ns;
                ns.scheduleId = getString(*nsVal, "scheduleId");
                ns.lineId = getString(*nsVal, "lineId");
                if (const auto* v = nsVal->find("legIndex"); v && v->isInt()) {
                    ns.legIndex = static_cast<int>(v->asInt());
                }
                ns.operatingGroupId = getString(*nsVal, "operatingGroupId");
                if (const auto* v = nsVal->find("operatingEntryIndex"); v && v->isInt()) {
                    ns.operatingEntryIndex = static_cast<int>(v->asInt());
                }
                if (const auto* v = nsVal->find("operatingStackedIndex"); v && v->isInt()) {
                    ns.operatingStackedIndex = static_cast<int>(v->asInt());
                }
                if (const auto* v = nsVal->find("operatingOrderId"); v && v->isInt()) {
                    ns.operatingOrderId = v->asInt();
                }
                if (const auto* v = nsVal->find("dispatchIndex"); v && v->isInt()) {
                    ns.dispatchIndex = static_cast<int>(v->asInt());
                }
                if (const auto* v = nsVal->find("importedTemplateCycleSec"); v && v->isInt()) {
                    ns.importedTemplateCycleSec = v->asInt();
                }
                ns.importedFirstDeparture =
                    getOptionalServiceTime(*nsVal, "importedFirstDeparture");
                if (const auto* blArr = nsVal->find("importedStopBaselines");
                    blArr && blArr->isArray()) {
                    for (const auto& bItem : blArr->asArray()) {
                        if (!bItem.isObject()) continue;
                        NimbyStopBaseline b;
                        b.occurrenceId = getString(bItem, "occurrenceId");
                        b.stationId = getString(bItem, "stationId");
                        if (const auto* v = bItem.find("rawStopIndex"); v && v->isInt()) {
                            b.rawStopIndex = static_cast<int>(v->asInt());
                        }
                        if (const auto* v = bItem.find("dwellSec"); v && v->isInt()) {
                            b.dwellSec = v->asInt();
                        }
                        if (const auto* v = bItem.find("runFromPrevSec"); v && v->isInt()) {
                            b.runFromPrevSec = v->asInt();
                        }
                        ns.importedStopBaselines.push_back(std::move(b));
                    }
                }
                tr.nimbySource = std::move(ns);
            }

            if (const auto* rVal = item.find("route"); rVal && rVal->isObject()) {
                tr.route.occurrences = jsonToOccurrences(rVal->find("occurrences"));
                tr.route.sectionIds = jsonToStringVec(rVal->find("sectionIds"));
                if (const auto* dArr = rVal->find("directions"); dArr && dArr->isArray()) {
                    for (const auto& dItem : dArr->asArray()) {
                        TraversalDirection td = TraversalDirection::StartToEnd;
                        if (!dItem.isString() || !stringToTraversal(dItem.asString(), td)) {
                            return OperationResult<LoadResult>::fail(
                                "INVALID_TRAVERSAL_DIRECTION",
                                "Invalid TraversalDirection in Train: " + tr.id);
                        }
                        tr.route.directions.push_back(td);
                    }
                }
                tr.route.anchorOccurrenceIds = jsonToStringVec(rVal->find("anchorOccurrenceIds"));
            }

            if (const auto* sVal = item.find("schedule"); sVal && sVal->isObject()) {
                tr.schedule.id = getString(*sVal, "id");
                if (const auto* recs = sVal->find("records"); recs && recs->isArray()) {
                    for (const auto& rItem : recs->asArray()) {
                        if (!rItem.isObject()) continue;
                        ScheduleRecord rec;
                        rec.occurrenceId = getString(rItem, "occurrenceId");
                        rec.stationId = getString(rItem, "stationId");
                        rec.arrivalTime = getOptionalServiceTime(rItem, "arrivalTime");
                        rec.departureTime = getOptionalServiceTime(rItem, "departureTime");
                        StopType st = StopType::None;
                        if (!stringToStopType(getString(rItem, "stopType", "None"), st)) {
                            return OperationResult<LoadResult>::fail(
                                "INVALID_STOP_TYPE",
                                "Invalid StopType in Train schedule: " + tr.id);
                        }
                        rec.stopType = st;
                        rec.platform = getString(rItem, "platform");
                        if (auto id = getString(rItem, "trackId"); !id.empty()) rec.trackId = id;
                        tr.schedule.records.push_back(std::move(rec));
                    }
                }
            }

            result.document.trains[tr.id] = std::move(tr);
        }
    }

    // 4. 解析 NetworkLayouts
    if (const auto* layArr = root.find("networkLayouts"); layArr && layArr->isArray()) {
        for (const auto& item : layArr->asArray()) {
            if (!item.isObject()) continue;
            NetworkLayout nl;
            nl.id = getString(item, "id");
            nl.name = getString(item, "name");
            NewEntityPolicy pol = NewEntityPolicy::AutoAdd;
            if (!stringToPolicy(getString(item, "newEntityPolicy", "AutoAdd"), pol)) {
                return OperationResult<LoadResult>::fail(
                    "INVALID_ENTITY_POLICY",
                    "Invalid NewEntityPolicy in NetworkLayout: " + nl.id);
            }
            nl.newEntityPolicy = pol;

            if (const auto* cfg = item.find("layoutConfig"); cfg && cfg->isObject()) {
                if (const auto* v = cfg->find("minX"); v && v->isNumber()) nl.layoutConfig.minX = v->asDouble();
                if (const auto* v = cfg->find("minY"); v && v->isNumber()) nl.layoutConfig.minY = v->asDouble();
                if (const auto* v = cfg->find("maxX"); v && v->isNumber()) nl.layoutConfig.maxX = v->asDouble();
                if (const auto* v = cfg->find("maxY"); v && v->isNumber()) nl.layoutConfig.maxY = v->asDouble();
                if (const auto* v = cfg->find("defaultZoom"); v && v->isNumber()) {
                    nl.layoutConfig.defaultZoom = v->asDouble();
                }
                if (const auto* v = cfg->find("showGrid"); v && v->isBool()) {
                    nl.layoutConfig.showGrid = v->asBool();
                }
                if (const auto* v = cfg->find("gridSize"); v && v->isNumber()) {
                    nl.layoutConfig.gridSize = v->asDouble();
                }
                if (const auto* v = cfg->find("snapToGrid"); v && v->isBool()) {
                    nl.layoutConfig.snapToGrid = v->asBool();
                }
                if (const auto* v = cfg->find("scrollX"); v && v->isNumber()) {
                    nl.layoutConfig.scrollX = v->asDouble();
                }
                if (const auto* v = cfg->find("scrollY"); v && v->isNumber()) {
                    nl.layoutConfig.scrollY = v->asDouble();
                }
            }

            if (const auto* slArr = item.find("stationLayouts"); slArr && slArr->isArray()) {
                for (const auto& slItem : slArr->asArray()) {
                    if (!slItem.isObject()) continue;
                    StationLayout sl;
                    sl.stationId = getString(slItem, "stationId");
                    sl.pos = jsonToPoint(slItem.find("pos"));
                    sl.labelOffset = jsonToPoint(slItem.find("labelOffset"));
                    if (const auto* v = slItem.find("visible"); v && v->isBool()) sl.visible = v->asBool();
                    if (const auto* v = slItem.find("locked"); v && v->isBool()) sl.locked = v->asBool();
                    nl.stationLayouts[sl.stationId] = std::move(sl);
                }
            }

            if (const auto* sclArr = item.find("sectionLayouts"); sclArr && sclArr->isArray()) {
                for (const auto& sclItem : sclArr->asArray()) {
                    if (!sclItem.isObject()) continue;
                    SectionLayout scl;
                    scl.sectionId = getString(sclItem, "sectionId");
                    if (const auto* wps = sclItem.find("waypoints"); wps && wps->isArray()) {
                        for (const auto& wp : wps->asArray()) {
                            scl.waypoints.push_back(jsonToPoint(&wp));
                        }
                    }
                    if (const auto* v = sclItem.find("parallelOffset"); v && v->isNumber()) {
                        scl.parallelOffset = v->asDouble();
                    }
                    scl.color = getString(sclItem, "color", "#000000");
                    if (const auto* v = sclItem.find("visible"); v && v->isBool()) scl.visible = v->asBool();
                    nl.sectionLayouts[scl.sectionId] = std::move(scl);
                }
            }

            if (const auto* llArr = item.find("lineLayouts"); llArr && llArr->isArray()) {
                for (const auto& llItem : llArr->asArray()) {
                    if (!llItem.isObject()) continue;
                    LineLayout ll;
                    ll.lineId = getString(llItem, "lineId");
                    ll.color = getString(llItem, "color", "#000000");
                    if (const auto* v = llItem.find("width"); v && v->isNumber()) ll.width = v->asDouble();
                    if (const auto* v = llItem.find("visible"); v && v->isBool()) ll.visible = v->asBool();
                    if (const auto* v = llItem.find("useParentColor"); v && v->isBool()) {
                        ll.useParentColor = v->asBool();
                    }
                    nl.lineLayouts[ll.lineId] = std::move(ll);
                }
            }

            result.document.networkLayouts[nl.id] = std::move(nl);
        }
    }

    // 5. 解析 DiagramConfigs
    if (const auto* dcArr = root.find("diagramConfigs"); dcArr && dcArr->isArray()) {
        for (const auto& item : dcArr->asArray()) {
            if (!item.isObject()) continue;
            DiagramConfig dc;
            dc.id = getString(item, "id");
            dc.name = getString(item, "name");
            if (const auto* dr = item.find("diagramRoute"); dr && dr->isObject()) {
                dc.diagramRoute.occurrences = jsonToOccurrences(dr->find("occurrences"));
                dc.diagramRoute.sectionIds = jsonToStringVec(dr->find("sectionIds"));
            }
            if (const auto* ts = item.find("timeStart"); ts && ts->isInt()) {
                dc.timeStart = ServiceTime{ts->asInt()};
            }
            if (const auto* te = item.find("timeEnd"); te && te->isInt()) {
                dc.timeEnd = ServiceTime{te->asInt()};
            }
            if (const auto* vs = item.find("viewState"); vs && vs->isObject()) {
                if (const auto* v = vs->find("zoomX"); v && v->isNumber()) dc.viewState.zoomX = v->asDouble();
                if (const auto* v = vs->find("zoomY"); v && v->isNumber()) dc.viewState.zoomY = v->asDouble();
                if (const auto* v = vs->find("scrollX"); v && v->isNumber()) dc.viewState.scrollX = v->asDouble();
                if (const auto* v = vs->find("scrollY"); v && v->isNumber()) dc.viewState.scrollY = v->asDouble();
            }
            result.document.diagramConfigs[dc.id] = std::move(dc);
        }
    }

    // 6. 解析 TrainNumberRanges
    if (const auto* nrArr = root.find("trainNumberRanges"); nrArr && nrArr->isArray()) {
        for (const auto& item : nrArr->asArray()) {
            if (!item.isObject()) continue;
            TrainNumberRange nr;
            nr.id = getString(item, "id");
            if (const auto* v = item.find("parentRangeId");
                v && v->isString() && !v->asString().empty()) {
                nr.parentRangeId = v->asString();
            }
            nr.label = getString(item, "label");
            nr.prefix = getString(item, "prefix");
            if (const auto* v = item.find("startNumber"); v && v->isInt()) {
                nr.startNumber = static_cast<int>(v->asInt());
            }
            if (const auto* v = item.find("endNumber"); v && v->isInt()) {
                nr.endNumber = static_cast<int>(v->asInt());
            }
            if (const auto* v = item.find("step"); v && v->isInt()) {
                nr.step = static_cast<int>(v->asInt());
            }
            if (const auto* v = item.find("zeroPadWidth"); v && v->isInt()) {
                nr.zeroPadWidth = static_cast<int>(v->asInt());
            }
            if (const auto* v = item.find("defaultTrainTypeId");
                v && v->isString() && !v->asString().empty()) {
                nr.defaultTrainTypeId = v->asString();
            }
            if (!nr.id.empty()) {
                result.document.trainNumberRanges[nr.id] = std::move(nr);
            }
        }
    }

    // 7. 解析 EditorDefaults（向后兼容旧版无此字段的存档）
    if (const auto* edObj = root.find("editorDefaults"); edObj && edObj->isObject()) {
        if (const auto* v = edObj->find("defaultBranchSectionType"); v && v->isString()) {
            DefaultBranchSectionType parsed = DefaultBranchSectionType::Bidirectional;
            if (stringToBranchSectionType(v->asString(), parsed)) {
                result.document.editorDefaults.defaultBranchSectionType = parsed;
            }
        }
        if (const auto* v = edObj->find("allowSignalBoxTurnback"); v && v->isBool()) {
            result.document.editorDefaults.allowSignalBoxTurnback = v->asBool();
        }
        if (const auto* v = edObj->find("defaultNewStationLevel"); v && v->isInt()) {
            result.document.editorDefaults.defaultNewStationLevel =
                std::clamp(static_cast<int>(v->asInt()), StationLevelConfig::kMinLevel,
                           StationLevelConfig::kMaxLevel);
        }
    }

    result.document.railwayNetwork.setAllowSignalBoxTurnback(
        result.document.editorDefaults.allowSignalBoxTurnback);

    // 8. 解析 NimbySyncBinding（向后兼容旧版无此字段的存档）
    if (const auto* nbObj = root.find("nimbySyncBinding"); nbObj && nbObj->isObject()) {
        result.document.nimbySyncBinding.boundSavePath = getString(*nbObj, "boundSavePath");
        if (const auto* v = nbObj->find("autoWatchSave"); v && v->isBool()) {
            result.document.nimbySyncBinding.autoWatchSave = v->asBool();
        }
        result.document.nimbySyncBinding.lastSaveRelease = getString(*nbObj, "lastSaveRelease");
        result.document.nimbySyncBinding.lastSyncFingerprint =
            getString(*nbObj, "lastSyncFingerprint");
        result.document.nimbySyncBinding.ignoredNimbyScheduleIds =
            jsonToStringVec(nbObj->find("ignoredNimbyScheduleIds"));
    }

    rebalanceOverlappingParallelSectionsOnLoad(result.document, 8.0, 2.0);

    if (runValidation) {
        result.validationIssues = validation::ProjectValidator::validateAll(result.document, false);
    }

    return OperationResult<LoadResult>::ok(std::move(result));
}

OperationResult<LoadResult> ProjectParser::loadFromFile(const std::string& filePath,
                                                        bool runValidation) {
    if (filePath.empty()) {
        return OperationResult<LoadResult>::fail("INVALID_PATH", "File path cannot be empty.");
    }
    std::ifstream ifs(pathFromUtf8(filePath), std::ios::binary);
    if (!ifs.is_open()) {
        ifs.open(fs::path(filePath), std::ios::binary);
    }
    if (!ifs.is_open()) {
        return OperationResult<LoadResult>::fail("IO_OPEN_FAILED",
                                                 "Failed to open project file: " + filePath);
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        return OperationResult<LoadResult>::fail("IO_READ_FAILED",
                                                 "Failed while reading project file: " + filePath);
    }
    return parseFromString(oss.str(), runValidation);
}

}  // namespace railweave::persistence
