#include "app/ProjectSession.h"
#include "core/Validation.h"
#include "import/CrossFileTrainLinker.h"
#include "import/MultiOud2Stitcher.h"
#include "import/Oud2Parser.h"
#include "import/Oud2TopologyBuilder.h"
#include "import/Oud2TrainExtractor.h"
#include "import/Oud2Types.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

#ifndef RAILWEAVE_OUD2_SAMPLES_DIR
#define RAILWEAVE_OUD2_SAMPLES_DIR "samples/oudFile"
#endif

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::import;
using namespace railweave::validation;

namespace {

std::string sampleFilePath(const std::string& filenameUtf8) {
    fs::path dir = fs::u8path(RAILWEAVE_OUD2_SAMPLES_DIR);
    if (!fs::exists(dir)) {
        dir = fs::u8path("samples/oudFile");
    }
    return (dir / fs::u8path(filenameUtf8)).u8string();
}

void testParserPrimitivesAndSyntheticEdgeCases() {
    assert(Oud2Parser::convertBgrHexToRgbHex("004080FF") == "#FF8040");
    assert(Oud2Parser::convertBgrHexToRgbHex("000000FF") == "#FF0000");
    assert(Oud2Parser::convertBgrHexToRgbHex("00804000") == "#004080");

    assert(Oud2Parser::parseOud2TimeSec("000") == 0);
    assert(Oud2Parser::parseOud2TimeSec("600") == 6 * 3600);
    assert(Oud2Parser::parseOud2TimeSec("2130") == 21 * 3600 + 30 * 60);
    assert(Oud2Parser::parseOud2TimeSec("71918") == 7 * 3600 + 19 * 60 + 18);
    assert(Oud2Parser::parseOud2TimeSec("101101") == 10 * 3600 + 11 * 60 + 1);

    {
        auto c = Oud2Parser::parseStopCell("1;600$0");
        assert(c.status == 1 && !c.arrivalSec && c.departureSec == 6 * 3600 && c.trackIndex == 0);
    }
    {
        auto c = Oud2Parser::parseStopCell("1;71918/$0");
        assert(c.status == 1 && c.arrivalSec == 7 * 3600 + 19 * 60 + 18 && !c.departureSec);
    }
    {
        auto c = Oud2Parser::parseStopCell("1;62408/62508$2");
        assert(c.status == 1 && c.arrivalSec == 6 * 3600 + 24 * 60 + 8 &&
               c.departureSec == 6 * 3600 + 25 * 60 + 8 && c.trackIndex == 2);
    }
    {
        auto c = Oud2Parser::parseStopCell("2$0");
        assert(c.status == 2 && !c.arrivalSec && !c.departureSec && c.trackIndex == 0);
    }
    {
        auto c = Oud2Parser::parseStopCell("2;71601/71601$0");
        assert(c.status == 2 && c.arrivalSec == 7 * 3600 + 16 * 60 + 1 &&
               c.departureSec == 7 * 3600 + 16 * 60 + 1);
    }

    // Synthetic UTF-8 BOM + CRLF + Ryakusyou=大分Ex. + 3-level TrainType flattening + hidden edge
    const std::string synthetic =
        "\xEF\xBB\xBF"
        "FileType=OuDiaSecond.1.17\r\n"
        "Rosen.\r\n"
        "Rosenmei=テスト線\r\n"
        "Eki.\r\nEkimei=甲\r\nEkijikokukeisiki=Jikokukeisiki_NoboriChaku\r\nEkikibo=Ekikibo_Syuyou\r\n.\r\n"
        "Eki.\r\nEkimei=乙\r\nEkijikokukeisiki=Jikokukeisiki_KudariChaku\r\nEkikibo=Ekikibo_Ippan\r\n.\r\n"
        "Eki.\r\nEkimei=丙\r\nEkijikokukeisiki=Jikokukeisiki_NoboriChaku\r\nEkikibo=Ekikibo_Ippan\r\n.\r\n"
        "Eki.\r\nEkimei=丁\r\nEkijikokukeisiki=Jikokukeisiki_KudariChaku\r\nEkikibo=Ekikibo_Syuyou\r\n.\r\n"
        "Ressyasyubetsu.\r\nSyubetsumei=特急\r\nRyakusyou=大分Ex.\r\nDiagramSenColor=000000FF\r\nDiagramSenStyle=SenStyle_Jissen\r\n.\r\n"
        "Ressyasyubetsu.\r\nSyubetsumei=子種別\r\nParentSyubetsuIndex=0\r\n.\r\n"
        "Ressyasyubetsu.\r\nSyubetsumei=孫種別\r\nParentSyubetsuIndex=1\r\n.\r\n"
        "Dia.\r\nDiaName=ダイヤ1\r\n"
        "Kudari.\r\n"
        "Ressya.\r\nHoukou=Kudari\r\nSyubetsu=2\r\nRessyabangou=T\r\nRessyamei=101\r\n"
        "EkiJikoku=1;2350$0,1;2355/2356$0,1;002/003$0,1;010/$0\r\n"
        "Operation0B=5/$\r\nOperation3A=4/0$/73929$\r\n"
        ".\r\n.\r\n.\r\n"
        "KitenJikoku=400\r\n.\r\n";

    auto parsed = Oud2Parser::parseFromString(synthetic, "test_syn", "test_syn.oud2");
    assert(parsed.success);
    const auto& doc = parsed.value.document;
    assert(doc.rosenName == "テスト線");
    assert(doc.kitenJikokuSec == 4 * 3600);
    assert(doc.stations.size() == 4);
    assert(doc.trainTypes.size() == 3);
    assert(doc.trainTypes[0].shortName == "大分Ex.");
    assert(doc.trainTypes[0].colorHex == "#FF0000");
    assert(doc.dias.size() == 1);
    assert(doc.dias[0].kudariTrains.size() == 1);
    assert(!doc.dias[0].kudariTrains[0].outerOps.empty());
    assert(!doc.dias[0].kudariTrains[0].outerOps[0].localTimeSec.has_value());
    assert(doc.dias[0].kudariTrains[0].outerOps[0].outerTimeSec == 7 * 3600 + 39 * 60 + 29);

    auto topoRes = Oud2TopologyBuilder::build(doc);
    assert(topoRes.success);
    assert(topoRes.value.isDoubleLine);
    // Should detect hidden cross-branch edge 乙(1) -> 丙(2)
    bool foundHidden = false;
    for (const auto& iss : topoRes.value.issues) {
        if (iss.code == "OUD2_HIDDEN_CORRIDOR_EDGE_ADDED") foundHidden = true;
    }
    assert(foundHidden);

    auto stitchCfg = StitchConfig::buildDefaultConfig({});
    auto stitchRes = MultiOud2Stitcher::buildImportNetworkCommand({topoRes.value}, stitchCfg);
    assert(stitchRes.success);

    ProjectSession session;
    assert(session.execute(std::move(stitchRes.value.command), false).success);

    auto extRes = Oud2TrainExtractor::extract(doc, session.document(), stitchRes.value.stationMapping);
    assert(extRes.success);
    bool flattenedInfo = false;
    for (const auto& iss : extRes.value.issues) {
        if (iss.code == "OUD2_TRAIN_TYPE_DEPTH_FLATTENED") flattenedInfo = true;
    }
    assert(flattenedInfo);
    assert(extRes.value.fragments.size() == 1);
    const auto& recs = extRes.value.fragments[0].train.schedule.records;
    assert(recs.size() == 4);
    // Cross-midnight monotonic check: 23:50 -> 23:55/23:56 -> 24:02/24:03 -> 24:10
    assert(recs[0].departureTime->seconds == 23 * 3600 + 50 * 60);
    assert(recs[2].arrivalTime->seconds == 24 * 3600 + 2 * 60);
    assert(recs[3].arrivalTime->seconds == 24 * 3600 + 10 * 60);

    std::cout << "[PASS] testParserPrimitivesAndSyntheticEdgeCases\n";
}

}  // namespace

int main() {
    testParserPrimitivesAndSyntheticEdgeCases();

    // 1. Parse all 4 real .oud2 files in samples/oudFile/
    struct FileSpec {
        std::string key;
        std::string filename;
    };
    const std::vector<FileSpec> specs = {
        {"nippo", "日豊本線.oud2"},
        {"chikushi", "筑紫本線・田川線.oud2"},
        {"nagasaki", "長崎本線.oud2"},
        {"kagoshima", "鹿児島・宮崎本線 - 都城線.oud2"},
    };

    std::vector<Oud2Document> docs;
    std::vector<SingleFileTopology> topos;
    for (const auto& sp : specs) {
        auto parsed = Oud2Parser::parseFromFile(sampleFilePath(sp.filename), sp.key);
        assert(parsed.success);
        const auto& d = parsed.value.document;
        assert(!d.stations.empty());
        assert(!d.trainTypes.empty());
        assert(!d.dias.empty());

        auto topo = Oud2TopologyBuilder::build(d);
        assert(topo.success);
        assert(topo.value.isDoubleLine);  // User Rule B: default double-track
        assert(topo.value.sectionNet.isDoubleLine);

        docs.push_back(d);
        topos.push_back(std::move(topo.value));
    }

    // Verify kagoshima has >= 2 Dias
    assert(docs[3].dias.size() == 2);
    assert(docs[3].dias[0].name == "複々線上り");
    assert(docs[3].dias[1].name == "複々線下り");

    // 2. Single-file topology invariants:
    // 2a. 日豊本線: 大神(31 & 44) merged via BrunchCoreEkiIndex; 葛原(3 & 84) distinct with Warning
    {
        const auto& nippoTopo = topos[0];
        assert(nippoTopo.ekiToLocalStationId.at(31) == nippoTopo.ekiToLocalStationId.at(44));
        assert(nippoTopo.ekiToLocalStationId.at(3) != nippoTopo.ekiToLocalStationId.at(84));

        bool hasKuzuharaWarning = false;
        for (const auto& iss : nippoTopo.issues) {
            if (iss.severity == ImportIssue::Severity::Warning &&
                iss.code == "OUD2_SAME_NAME_STATIONS" &&
                iss.message.find("葛原") != std::string::npos) {
                hasKuzuharaWarning = true;
            }
        }
        assert(hasKuzuharaWarning);
    }

    // 2b. 長崎本線: 田平(94 & 112) merged; 岩の上(113) & 平戸(114) connected
    {
        const auto& nagaTopo = topos[2];
        assert(nagaTopo.ekiToLocalStationId.at(94) == nagaTopo.ekiToLocalStationId.at(112));
        assert(nagaTopo.ekiToLocalStationId.at(112) != nagaTopo.ekiToLocalStationId.at(113));
        assert(nagaTopo.ekiToLocalStationId.at(113) != nagaTopo.ekiToLocalStationId.at(114));
    }

    // 3. Multi-file stitching across all 4 Kyushu files
    auto proposals = MultiOud2Stitcher::discoverProposals(topos);
    assert(!proposals.empty());

    std::unordered_set<std::string> recommendedNames;
    std::unordered_set<std::string> nonRecommendedNames;
    for (const auto& p : proposals) {
        if (p.stronglyRecommended) {
            recommendedNames.insert(p.normalizedName);
        } else {
            nonRecommendedNames.insert(p.normalizedName);
        }
    }
    assert(recommendedNames.count("小倉") > 0);
    assert(recommendedNames.count("鳥栖") > 0);
    assert(recommendedNames.count("行橋") > 0);
    assert(recommendedNames.count("宮崎") > 0);
    assert(recommendedNames.count("折尾") > 0);
    assert(recommendedNames.count("福岡") > 0);
    assert(nonRecommendedNames.count("塩浜") > 0);
    assert(nonRecommendedNames.count("白石") > 0);

    auto stitchCfg = StitchConfig::buildDefaultConfig(proposals);
    auto stitchPlan = MultiOud2Stitcher::buildImportNetworkCommand(topos, stitchCfg);
    assert(stitchPlan.success);
    assert(stitchPlan.value.command != nullptr);

    ProjectSession session;
    assert(session.execute(std::move(stitchPlan.value.command), false).success);

    // Validate stitched network via ProjectValidator
    {
        auto valIssues = ProjectValidator::validateAll(session.document(), false);
        assert(!ProjectValidator::hasBlockingErrors(valIssues));
    }

    // Verify shared junctions merged into single global StationID while 塩浜 stayed distinct
    const auto& mapping = stitchPlan.value.stationMapping;
    assert(mapping.findStationId("nippo", 0) == mapping.findStationId("kagoshima", 6));      // 小倉
    assert(mapping.findStationId("nagasaki", 51) == mapping.findStationId("kagoshima", 48)); // 鳥栖
    assert(mapping.findStationId("nippo", 10) == mapping.findStationId("chikushi", 88));     // 行橋
    assert(mapping.findStationId("nippo", 115) == mapping.findStationId("kagoshima", 203));  // 宮崎
    assert(mapping.findStationId("nippo", 92) != mapping.findStationId("kagoshima", 119));   // 塩浜 separate

    // Undo / Redo cleanliness for network stitch
    const std::size_t stitchedStations = session.document().railwayNetwork.stations().size();
    const std::size_t stitchedSections = session.document().railwayNetwork.sections().size();
    const std::size_t stitchedLines = session.document().railwayNetwork.lines().size();
    assert(stitchedStations > 400);
    assert(stitchedSections > 800);
    assert(stitchedLines >= 14);

    // Verify all stitched stations have layout positions spanning distinct bands and never overlap (< 65px)
    {
        const auto layIt = session.document().networkLayouts.find(session.activeLayoutId());
        assert(layIt != session.document().networkLayouts.end());
        assert(layIt->second.stationLayouts.size() == stitchedStations);

        std::vector<Point2D> coords;
        coords.reserve(stitchedStations);
        double minY = 1e18;
        double maxY = -1e18;
        for (const auto& [sid, sl] : layIt->second.stationLayouts) {
            (void)sid;
            coords.push_back(sl.pos);
            if (sl.pos.y < minY) minY = sl.pos.y;
            if (sl.pos.y > maxY) maxY = sl.pos.y;
        }
        assert(maxY - minY >= 500.0);
        for (std::size_t i = 0; i < coords.size(); ++i) {
            for (std::size_t j = i + 1; j < coords.size(); ++j) {
                const double dx = coords[i].x - coords[j].x;
                const double dy = coords[i].y - coords[j].y;
                assert(std::hypot(dx, dy) >= 65.0 - 1e-6);
            }
        }

        // Verify no abrupt V-spikes (a degree-2 station jumping >1200px to both neighbors while neighbors < 400px apart)
        for (const auto& [sid, st] : session.document().railwayNetwork.stations()) {
            (void)st;
            const auto adj = session.document().railwayNetwork.getAdjacentStations(sid);
            if (adj.size() != 2) continue;
            const Point2D ps = layIt->second.stationLayouts.at(sid).pos;
            const Point2D pu = layIt->second.stationLayouts.at(adj[0]->id).pos;
            const Point2D pv = layIt->second.stationLayouts.at(adj[1]->id).pos;
            const double lenUs = std::hypot(ps.x - pu.x, ps.y - pu.y);
            const double lenSv = std::hypot(pv.x - ps.x, pv.y - ps.y);
            const double lenUv = std::hypot(pv.x - pu.x, pv.y - pu.y);
            assert(!(lenUs > 1200.0 && lenSv > 1200.0 && lenUv < 400.0));
        }
    }

    assert(session.undo().success);
    assert(session.document().railwayNetwork.stations().empty());
    assert(session.document().railwayNetwork.sections().empty());
    assert(session.document().railwayNetwork.lines().empty());
    assert(session.redo().success);
    assert(session.document().railwayNetwork.stations().size() == stitchedStations);
    assert(session.document().railwayNetwork.sections().size() == stitchedSections);
    assert(session.document().railwayNetwork.lines().size() == stitchedLines);

    // 4. Phase 6B-1: Extract trains across all 4 files
    auto extractRes = Oud2TrainExtractor::extractBatch(docs, session.document(), mapping);
    assert(extractRes.success);
    assert(!extractRes.value.newTrainTypes.empty());
    assert(!extractRes.value.fragments.empty());

    // Verify User Rule C warning OUD2_EXTRA_DIAS_SKIPPED on kagoshima
    bool sawExtraDiaWarning = false;
    for (const auto& iss : extractRes.value.issues) {
        if (iss.severity == ImportIssue::Severity::Warning &&
            iss.code == "OUD2_EXTRA_DIAS_SKIPPED" &&
            iss.fileKey == "kagoshima") {
            assert(iss.message.find("複々線上り") != std::string::npos);
            assert(iss.message.find("複々線下り") != std::string::npos);
            sawExtraDiaWarning = true;
        }
    }
    assert(sawExtraDiaWarning);

    // Verify Nobori reversed EkiJikoku produces valid monotonic times
    int noboriCount = 0;
    for (const auto& frag : extractRes.value.fragments) {
        if (frag.direction == Oud2Direction::Nobori) {
            ++noboriCount;
            std::optional<int64_t> prevT;
            for (const auto& rec : frag.train.schedule.records) {
                if (rec.arrivalTime) {
                    if (prevT) assert(rec.arrivalTime->seconds >= *prevT);
                    prevT = rec.arrivalTime->seconds;
                }
                if (rec.departureTime) {
                    if (prevT) assert(rec.departureTime->seconds >= *prevT);
                    prevT = rec.departureTime->seconds;
                }
            }
        }
    }
    assert(noboriCount > 0);

    // 5. Phase 6B-2: Cross-file train linking + User Rule A verification
    auto linkPlan = CrossFileTrainLinker::buildImportTrainsCommand(
        session.document(),
        extractRes.value.newTrainTypes,
        extractRes.value.fragments);
    assert(linkPlan.success);
    assert(!linkPlan.value.selectedLinks.empty());

    // Verify K 819 (kagoshima -> nippo to 豊後高田 via Operation=4) is linked
    bool foundK819KudariLink = false;
    bool foundK819NoboriLink = false;
    for (const auto& lk : linkPlan.value.selectedLinks) {
        if (lk.fromFileKey == "kagoshima" && lk.toFileKey == "nippo" && lk.hasOperation4Match) {
            foundK819KudariLink = true;
            assert(lk.score >= 75);
        }
        if (lk.fromFileKey == "nippo" && lk.toFileKey == "kagoshima" && lk.hasOperation4Match) {
            foundK819NoboriLink = true;
            assert(lk.score >= 75);
        }
        // User Rule A check: NEVER link TKK 233 (玄海 vs あまくさ) or any different train types
        assert(!(lk.fromFileKey == "chikushi" && lk.toFileKey == "kagoshima" &&
                 lk.rationale.find("TKK 233") != std::string::npos));
    }
    assert(foundK819KudariLink);
    assert(foundK819NoboriLink);

    // Explicitly verify NO candidate links any TKK 233 fragment across chikushi & kagoshima
    for (const auto& c : linkPlan.value.candidates) {
        std::string numA;
        std::string numB;
        TrainTypeID typeA;
        TrainTypeID typeB;
        for (const auto& f : extractRes.value.fragments) {
            if (f.fragmentId == c.fromFragmentId) {
                numA = f.train.trainNumber;
                typeA = f.resolvedTrainTypeId;
            }
            if (f.fragmentId == c.toFragmentId) {
                numB = f.train.trainNumber;
                typeB = f.resolvedTrainTypeId;
            }
        }
        assert(typeA == typeB);
        assert(!(numA == "TKK 233" && numB == "TKK 233"));
    }

    // Verify merged K 819 chain covers both 太刀浦 (kagoshima) and 豊後高田 (nippo)
    const StationID tachiuraId = *mapping.findStationId("kagoshima", 0);
    const StationID bungoTakadaId = *mapping.findStationId("nippo", 34);
    bool foundFullK819Train = false;
    for (const auto& tr : linkPlan.value.finalTrains) {
        if (tr.trainNumber == "K 819" &&
            !tr.route.occurrences.empty() &&
            tr.route.occurrences.front().stationId == tachiuraId &&
            tr.route.occurrences.back().stationId == bungoTakadaId) {
            foundFullK819Train = true;
            break;
        }
    }
    assert(foundFullK819Train);

    // Execute train import command and validate ENTIRE ProjectDocument!
    const std::size_t initialTrainTypesCount = session.document().trainTypes.size();
    assert(session.execute(std::move(linkPlan.value.command), false).success);
    assert(session.document().trainTypes.size() > initialTrainTypesCount);
    {
        auto valIssues = ProjectValidator::validateAll(session.document(), false);
        for (const auto& vi : valIssues) {
            if (vi.severity == ValidationSeverity::Basic ||
                vi.severity == ValidationSeverity::Structural ||
                (vi.severity == ValidationSeverity::Global && vi.errorCode != "ISOLATED_STATION")) {
                std::cerr << "Validation blocking error: " << vi.errorCode << " - " << vi.message
                          << "\n";
            }
        }
        assert(!ProjectValidator::hasBlockingErrors(valIssues));
    }

    // Undo train import cleanly removes all imported trains and newly added train types
    assert(session.undo().success);
    assert(session.document().trains.empty());
    assert(session.document().trainTypes.size() == initialTrainTypesCount);

    // Redo restores them
    assert(session.redo().success);
    assert(session.document().trains.size() == linkPlan.value.finalTrains.size());
    assert(session.document().trainTypes.size() > initialTrainTypesCount);

    std::cout << "[PASS] Oud2ImportTests passed across all 4 Kyushu .oud2 files! "
              << "(stations=" << stitchedStations
              << ", sections=" << stitchedSections
              << ", lines=" << stitchedLines
              << ", fragments=" << extractRes.value.fragments.size()
              << ", finalTrains=" << session.document().trains.size()
              << ", selectedLinks=" << linkPlan.value.selectedLinks.size() << ")\n";
    return 0;
}
