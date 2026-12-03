#include "logic/StationMatcher.h"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_map>

namespace railweave::logic {

namespace {

const std::unordered_map<uint32_t, uint32_t>& cjkCanonicalMap() {
    static const std::unordered_map<uint32_t, uint32_t> kMap = {
        // 题目显式要求的铁路高频中日简繁异体双向归一映射
        {U'別', U'别'}, {U'别', U'别'},
        {U'亀', U'龟'}, {U'龜', U'龟'}, {U'龟', U'龟'},
        {U'諫', U'谏'}, {U'谏', U'谏'},
        {U'國', U'国'}, {U'国', U'国'},
        {U'濱', U'滨'}, {U'浜', U'滨'}, {U'滨', U'滨'},
        {U'島', U'岛'}, {U'嶋', U'岛'}, {U'岛', U'岛'},
        {U'驛', U'站'}, {U'駅', U'站'}, {U'站', U'站'},
        {U'廣', U'广'}, {U'広', U'广'}, {U'广', U'广'},
        {U'長', U'长'}, {U'长', U'长'},
        {U'豐', U'丰'}, {U'豊', U'丰'}, {U'丰', U'丰'},
        {U'櫻', U'樱'}, {U'桜', U'樱'}, {U'樱', U'樱'},
        {U'澤', U'泽'}, {U'沢', U'泽'}, {U'泽', U'泽'},
        {U'龍', U'龙'}, {U'竜', U'龙'}, {U'龙', U'龙'},
        {U'鐵', U'铁'}, {U'鉄', U'铁'}, {U'铁', U'铁'},
        {U'邊', U'边'}, {U'辺', U'边'}, {U'邉', U'边'}, {U'边', U'边'},
        {U'齊', U'齐'}, {U'斉', U'齐'}, {U'齐', U'齐'},
        {U'會', U'会'}, {U'会', U'会'},
        {U'關', U'关'}, {U'関', U'关'}, {U'关', U'关'},
        {U'東', U'东'}, {U'东', U'东'},
        {U'門', U'门'}, {U'门', U'门'},
        {U'鳥', U'鸟'}, {U'鸟', U'鸟'},
        {U'馬', U'马'}, {U'马', U'马'},
        {U'雲', U'云'}, {U'云', U'云'},
        {U'﨑', U'崎'}, {U'崎', U'崎'},
        {U'宮', U'宫'}, {U'宫', U'宫'},
        {U'間', U'间'}, {U'间', U'间'},
        {U'開', U'开'}, {U'开', U'开'},
        {U'見', U'见'}, {U'见', U'见'},
        {U'黒', U'黑'}, {U'黑', U'黑'},
        {U'県', U'县'}, {U'縣', U'县'}, {U'县', U'县'},
        {U'區', U'区'}, {U'区', U'区'},
        {U'線', U'线'}, {U'线', U'线'},

        // 常见日本/中国铁路地名扩展字形
        {U'後', U'后'}, {U'后', U'后'},
        {U'曽', U'曾'}, {U'曾', U'曾'},
        {U'橋', U'桥'}, {U'桥', U'桥'},
        {U'塚', U'冢'}, {U'冢', U'冢'},
        {U'倉', U'仓'}, {U'仓', U'仓'},
        {U'脇', U'胁'}, {U'胁', U'胁'},
        {U'築', U'筑'}, {U'筑', U'筑'},
        {U'鶴', U'鹤'}, {U'鹤', U'鹤'},
        {U'學', U'学'}, {U'学', U'学'},
        {U'園', U'园'}, {U'园', U'园'},
        {U'榮', U'荣'}, {U'栄', U'荣'}, {U'荣', U'荣'},
        {U'稲', U'稻'}, {U'稻', U'稻'},
        {U'穂', U'穗'}, {U'穗', U'穗'},
        {U'舊', U'旧'}, {U'旧', U'旧'},
        {U'萬', U'万'}, {U'万', U'万'},
        {U'圓', U'圆'}, {U'円', U'圆'}, {U'圆', U'圆'},
        {U'戶', U'户'}, {U'戸', U'户'}, {U'户', U'户'},
        {U'鹽', U'盐'}, {U'塩', U'盐'}, {U'盐', U'盐'},
        {U'樂', U'乐'}, {U'楽', U'乐'}, {U'乐', U'乐'},
        {U'氣', U'气'}, {U'気', U'气'}, {U'气', U'气'},
        {U'淺', U'浅'}, {U'浅', U'浅'},
        {U'滿', U'满'}, {U'満', U'满'}, {U'满', U'满'},
        {U'濟', U'济'}, {U'済', U'济'}, {U'济', U'济'},
        {U'灣', U'湾'}, {U'湾', U'湾'},
        {U'瀧', U'滝'}, {U'滝', U'滝'},
        {U'澁', U'涩'}, {U'渋', U'涩'}, {U'涩', U'涩'},
        {U'發', U'发'}, {U'発', U'发'}, {U'发', U'发'},
        {U'電', U'电'}, {U'电', U'电'},
        {U'風', U'风'}, {U'风', U'风'},
        {U'陽', U'阳'}, {U'阳', U'阳'},
        {U'陰', U'阴'}, {U'阴', U'阴'},
        {U'陸', U'陆'}, {U'陆', U'陆'},
        {U'隱', U'隐'}, {U'隠', U'隐'}, {U'隐', U'隐'},
        {U'難', U'难'}, {U'难', U'难'},
        {U'靜', U'静'}, {U'静', U'静'},
        {U'頭', U'头'}, {U'头', U'头'},
        {U'飛', U'飞'}, {U'飞', U'飞'},
        {U'館', U'馆'}, {U'馆', U'馆'},
        {U'髙', U'高'}, {U'高', U'高'},
        {U'麥', U'麦'}, {U'麦', U'麦'},
        {U'麵', U'面'}, {U'麺', U'面'}, {U'面', U'面'},
        {U'轉', U'转'}, {U'転', U'转'}, {U'转', U'转'},
        {U'輕', U'轻'}, {U'軽', U'轻'}, {U'轻', U'轻'},
        {U'輪', U'轮'}, {U'轮', U'轮'},
        {U'遠', U'远'}, {U'远', U'远'},
        {U'遲', U'迟'}, {U'遅', U'迟'}, {U'迟', U'迟'},
        {U'鄉', U'乡'}, {U'郷', U'乡'}, {U'乡', U'乡'},
        {U'銀', U'银'}, {U'银', U'银'},
        {U'錢', U'钱'}, {U'銭', U'钱'}, {U'钱', U'钱'},
        {U'錦', U'锦'}, {U'锦', U'锦'},
        {U'鎮', U'镇'}, {U'镇', U'镇'},
        {U'經', U'经'}, {U'経', U'经'}, {U'经', U'经'},
        {U'總', U'总'}, {U'総', U'总'}, {U'总', U'总'},
        {U'綠', U'绿'}, {U'緑', U'绿'}, {U'绿', U'绿'},
        {U'繪', U'绘'}, {U'絵', U'绘'}, {U'绘', U'绘'},
        {U'續', U'续'}, {U'続', U'续'}, {U'续', U'续'},
        {U'觀', U'观'}, {U'観', U'观'}, {U'观', U'观'},
        {U'覺', U'觉'}, {U'覚', U'觉'}, {U'觉', U'觉'},
        {U'議', U'议'}, {U'议', U'议'},
        {U'兩', U'两'}, {U'両', U'两'}, {U'两', U'两'},
        {U'與', U'与'}, {U'与', U'与'},
        {U'並', U'并'}, {U'并', U'并'},
        {U'亞', U'亚'}, {U'亜', U'亚'}, {U'亚', U'亚'},
        {U'傳', U'传'}, {U'伝', U'传'}, {U'传', U'传'},
        {U'兒', U'儿'}, {U'児', U'儿'}, {U'儿', U'儿'},
        {U'單', U'单'}, {U'単', U'单'}, {U'单', U'单'},
        {U'嚴', U'严'}, {U'厳', U'严'}, {U'严', U'严'},
        {U'圖', U'图'}, {U'図', U'图'}, {U'图', U'图'},
        {U'團', U'团'}, {U'団', U'团'}, {U'团', U'团'},
        {U'壓', U'压'}, {U'圧', U'压'}, {U'压', U'压'},
        {U'應', U'应'}, {U'応', U'应'}, {U'应', U'应'},
        {U'廳', U'厅'}, {U'庁', U'厅'}, {U'厅', U'厅'},
        {U'當', U'当'}, {U'当', U'当'},
        {U'戰', U'战'}, {U'戦', U'战'}, {U'战', U'战'},
        {U'擴', U'扩'}, {U'拡', U'扩'}, {U'扩', U'扩'},
        {U'曉', U'晓'}, {U'暁', U'晓'}, {U'晓', U'晓'},
        {U'點', U'点'}, {U'点', U'点'},
        {U'燒', U'烧'}, {U'焼', U'烧'}, {U'烧', U'烧'},
        {U'愛', U'爱'}, {U'爱', U'爱'},
        {U'獨', U'独'}, {U'独', U'独'},
        {U'積', U'积'}, {U'积', U'积'},
        {U'絲', U'丝'}, {U'糸', U'丝'}, {U'丝', U'丝'},
        {U'練', U'练'}, {U'练', U'练'},
        {U'繩', U'绳'}, {U'縄', U'绳'}, {U'绳', U'绳'},
        {U'聽', U'听'}, {U'聴', U'听'}, {U'听', U'听'},
        {U'藥', U'药'}, {U'薬', U'药'}, {U'药', U'药'},
        {U'衛', U'卫'}, {U'卫', U'卫'},
        {U'證', U'证'}, {U'証', U'证'}, {U'证', U'证'},
        {U'讀', U'读'}, {U'読', U'读'}, {U'读', U'读'},
        {U'順', U'顺'}, {U'顺', U'顺'},
        {U'須', U'须'}, {U'须', U'须'},
        {U'領', U'领'}, {U'领', U'领'},
        {U'題', U'题'}, {U'题', U'题'},
        {U'飯', U'饭'}, {U'饭', U'饭'},
        {U'歸', U'归'}, {U'帰', U'归'}, {U'归', U'归'},
        {U'對', U'对'}, {U'対', U'对'}, {U'对', U'对'},
        {U'專', U'专'}, {U'専', U'专'}, {U'专', U'专'},
        {U'實', U'实'}, {U'実', U'实'}, {U'实', U'实'},
        {U'寶', U'宝'}, {U'宝', U'宝'},
        {U'壽', U'寿'}, {U'寿', U'寿'},
        {U'ヶ', U'ケ'}, {U'ケ', U'ケ'},
    };
    return kMap;
}

uint32_t foldFullWidthAndAsciiLower(uint32_t cp) {
    if (cp == 0x3000) {
        return U' ';
    }
    if (cp >= 0xFF01 && cp <= 0xFF5E) {
        cp = cp - 0xFF01 + 0x21;
    }
    if (cp >= U'A' && cp <= U'Z') {
        cp = cp - U'A' + U'a';
    }
    return cp;
}

bool isWhitespaceCp(uint32_t cp) {
    return cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\n';
}

bool isSeparatorOrPunct(uint32_t cp) {
    return isWhitespaceCp(cp) || cp == U'-' || cp == U'_' || cp == U'.' ||
           cp == U'\'' || cp == 0x2019 || cp == 0x2010 || cp == 0x30FB;
}

bool isPureAsciiStr(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char c : s) {
        if (c >= 0x80) {
            return false;
        }
    }
    return true;
}

double codepointSimilarity(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    if (a.empty() && b.empty()) {
        return 1.0;
    }
    if (a.empty() || b.empty()) {
        return 0.0;
    }
    const std::size_t maxLen = std::max(a.size(), b.size());
    const std::size_t dist = StationMatcher::levenshteinDistance(a, b);
    double sim = 1.0 - static_cast<double>(dist) / static_cast<double>(maxLen);
    if (sim < 0.0) {
        sim = 0.0;
    }

    // 子串包含兜底加权，但不超过 0.98（确保精确匹配永远排在最前）
    if (a.size() >= 2 && b.size() >= 2) {
        const auto& shorter = (a.size() <= b.size()) ? a : b;
        const auto& longer = (a.size() <= b.size()) ? b : a;
        if (std::search(longer.begin(), longer.end(), shorter.begin(), shorter.end()) !=
            longer.end()) {
            const double ratio =
                static_cast<double>(shorter.size()) / static_cast<double>(longer.size());
            const double containScore = std::min(0.98, 0.55 + 0.40 * ratio);
            sim = std::max(sim, containScore);
        }
    }

    return sim;
}

}  // namespace

std::vector<uint32_t> StationMatcher::decodeUtf8(const std::string& utf8) {
    std::vector<uint32_t> out;
    out.reserve(utf8.size());
    std::size_t i = 0;
    const std::size_t n = utf8.size();

    while (i < n) {
        const unsigned char b0 = static_cast<unsigned char>(utf8[i]);
        if (b0 < 0x80) {
            out.push_back(static_cast<uint32_t>(b0));
            ++i;
        } else if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 < n && (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80) {
                uint32_t cp = (static_cast<uint32_t>(b0 & 0x1F) << 6) |
                              static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3F);
                if (cp < 0x80) {
                    cp = 0xFFFD;
                }
                out.push_back(cp);
                i += 2;
            } else {
                out.push_back(0xFFFD);
                ++i;
            }
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 < n &&
                (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80 &&
                (static_cast<unsigned char>(utf8[i + 2]) & 0xC0) == 0x80) {
                uint32_t cp = (static_cast<uint32_t>(b0 & 0x0F) << 12) |
                              (static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) |
                              static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 2]) & 0x3F);
                if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    cp = 0xFFFD;
                }
                out.push_back(cp);
                i += 3;
            } else {
                out.push_back(0xFFFD);
                ++i;
            }
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 < n &&
                (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80 &&
                (static_cast<unsigned char>(utf8[i + 2]) & 0xC0) == 0x80 &&
                (static_cast<unsigned char>(utf8[i + 3]) & 0xC0) == 0x80) {
                uint32_t cp = (static_cast<uint32_t>(b0 & 0x07) << 18) |
                              (static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 12) |
                              (static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 2]) & 0x3F) << 6) |
                              static_cast<uint32_t>(static_cast<unsigned char>(utf8[i + 3]) & 0x3F);
                if (cp < 0x10000 || cp > 0x10FFFF) {
                    cp = 0xFFFD;
                }
                out.push_back(cp);
                i += 4;
            } else {
                out.push_back(0xFFFD);
                ++i;
            }
        } else {
            out.push_back(0xFFFD);
            ++i;
        }
    }
    return out;
}

std::string StationMatcher::encodeUtf8(const std::vector<uint32_t>& codepoints) {
    std::string out;
    out.reserve(codepoints.size() * 2);
    for (uint32_t cp : codepoints) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string StationMatcher::normalizeStationName(const std::string& raw) {
    const std::vector<uint32_t> cps = decodeUtf8(raw);
    const auto& cmap = cjkCanonicalMap();

    std::vector<uint32_t> norm;
    norm.reserve(cps.size());
    for (uint32_t cp : cps) {
        cp = foldFullWidthAndAsciiLower(cp);
        if (isWhitespaceCp(cp)) {
            continue;
        }
        auto it = cmap.find(cp);
        if (it != cmap.end()) {
            cp = it->second;
        }
        norm.push_back(cp);
    }

    // 剥离末尾「駅 / 驛 / 站」（三者均已归一为 U'站'），单字站名本身不剥离
    if (norm.size() > 1 && norm.back() == U'站') {
        norm.pop_back();
    }

    return encodeUtf8(norm);
}

std::string StationMatcher::normalizeAsciiName(const std::string& raw) {
    const std::vector<uint32_t> cps = decodeUtf8(raw);
    std::vector<uint32_t> norm;
    norm.reserve(cps.size());
    for (uint32_t cp : cps) {
        cp = foldFullWidthAndAsciiLower(cp);
        if (isSeparatorOrPunct(cp)) {
            continue;
        }
        norm.push_back(cp);
    }
    return encodeUtf8(norm);
}

std::size_t StationMatcher::levenshteinDistance(const std::vector<uint32_t>& a,
                                                const std::vector<uint32_t>& b) {
    const std::size_t n = a.size();
    const std::size_t m = b.size();
    if (n == 0) {
        return m;
    }
    if (m == 0) {
        return n;
    }
    if (n < m) {
        return levenshteinDistance(b, a);
    }

    std::vector<std::size_t> prev(m + 1);
    std::vector<std::size_t> curr(m + 1);
    for (std::size_t j = 0; j <= m; ++j) {
        prev[j] = j;
    }

    for (std::size_t i = 1; i <= n; ++i) {
        curr[0] = i;
        for (std::size_t j = 1; j <= m; ++j) {
            const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            curr[j] = std::min({prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, curr);
    }
    return prev[m];
}

double StationMatcher::normalizedSimilarity(const std::string& a, const std::string& b) {
    const std::string na = normalizeStationName(a);
    const std::string nb = normalizeStationName(b);
    return codepointSimilarity(decodeUtf8(na), decodeUtf8(nb));
}

std::vector<StationMatchCandidate> StationMatcher::match(const core::RailwayNetwork& net,
                                                         const std::string& rawPrimaryName,
                                                         const std::string& rawEnglishName,
                                                         std::size_t maxCandidates,
                                                         bool includeSignalBoxes) {
    if (maxCandidates == 0) {
        return {};
    }

    const std::string normPrimary = normalizeStationName(rawPrimaryName);
    const std::string normEnglish = normalizeAsciiName(rawEnglishName);
    if (normPrimary.empty() && normEnglish.empty()) {
        return {};
    }

    const std::vector<uint32_t> primaryCps = decodeUtf8(normPrimary);
    const std::vector<uint32_t> englishCps = decodeUtf8(normEnglish);

    std::vector<StationMatchCandidate> candidates;
    candidates.reserve(net.stations().size());

    for (const auto& [stationId, st] : net.stations()) {
        if (!includeSignalBoxes && st.isSignalBox()) {
            continue;
        }
        const std::string stNormName = normalizeStationName(st.name);
        const std::string stNormShort = normalizeStationName(st.shortName);
        const std::string stAsciiName = normalizeAsciiName(st.name);
        const std::string stAsciiShort = normalizeAsciiName(st.shortName);

        const std::vector<uint32_t> stNameCps = decodeUtf8(stNormName);
        const std::vector<uint32_t> stShortCps = decodeUtf8(stNormShort);
        const std::vector<uint32_t> stAsciiNameCps = decodeUtf8(stAsciiName);
        const std::vector<uint32_t> stAsciiShortCps = decodeUtf8(stAsciiShort);

        const bool primaryExact =
            !normPrimary.empty() &&
            (normPrimary == stNormName || (!stNormShort.empty() && normPrimary == stNormShort));

        const bool englishExact =
            !normEnglish.empty() &&
            ((!stAsciiShort.empty() && normEnglish == stAsciiShort) ||
             (!stAsciiName.empty() && normEnglish == stAsciiName));

        double primarySim = 0.0;
        if (!primaryCps.empty()) {
            primarySim = codepointSimilarity(primaryCps, stNameCps);
            if (!stShortCps.empty()) {
                primarySim = std::max(primarySim, codepointSimilarity(primaryCps, stShortCps));
            }
        }

        double englishSim = 0.0;
        const bool stationHasEnglishTarget = !stAsciiShort.empty() || isPureAsciiStr(st.name);
        if (!englishCps.empty()) {
            if (!stAsciiShortCps.empty()) {
                englishSim = codepointSimilarity(englishCps, stAsciiShortCps);
            }
            if (!stAsciiNameCps.empty()) {
                englishSim = std::max(englishSim, codepointSimilarity(englishCps, stAsciiNameCps));
            }
        }

        bool exactNormalized = false;
        double score = 0.0;

        if (primaryExact) {
            exactNormalized = true;
            if (!englishCps.empty() && stationHasEnglishTarget) {
                score = 0.95 + 0.05 * englishSim;
            } else {
                score = 1.0;
            }
        } else if (englishExact) {
            exactNormalized = primaryCps.empty();
            score = primaryCps.empty() ? 1.0 : (0.90 + 0.09 * primarySim);
        } else if (!primaryCps.empty() && !englishCps.empty() && stationHasEnglishTarget) {
            score = std::max(0.75 * primarySim + 0.25 * englishSim, 0.85 * englishSim);
        } else if (!primaryCps.empty()) {
            score = primarySim;
        } else {
            score = englishSim;
        }

        if (score < 0.30 && !exactNormalized) {
            continue;
        }

        StationMatchCandidate cand;
        cand.stationId = stationId;
        cand.stationName = st.name;
        cand.score = score;
        cand.exactNormalized = exactNormalized;
        cand.ambiguous = false;
        candidates.push_back(std::move(cand));
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const StationMatchCandidate& a, const StationMatchCandidate& b) {
                  if (a.exactNormalized != b.exactNormalized) {
                      return a.exactNormalized > b.exactNormalized;
                  }
                  if (std::abs(a.score - b.score) > 1e-9) {
                      return a.score > b.score;
                  }
                  return std::tie(a.stationName, a.stationId) <
                         std::tie(b.stationName, b.stationId);
              });

    if (candidates.size() >= 2) {
        const auto& top = candidates[0];
        std::size_t tiedCount = 1;
        for (std::size_t i = 1; i < candidates.size(); ++i) {
            const auto& cur = candidates[i];
            const bool exactTie =
                top.exactNormalized && cur.exactNormalized && std::abs(top.score - cur.score) < 1e-6;
            const bool fuzzyTie =
                !top.exactNormalized && top.score >= 0.50 && std::abs(top.score - cur.score) < 0.02;
            if (exactTie || fuzzyTie) {
                ++tiedCount;
            } else {
                break;
            }
        }
        if (tiedCount > 1) {
            for (std::size_t i = 0; i < tiedCount; ++i) {
                candidates[i].ambiguous = true;
            }
        }
    }

    if (candidates.size() > maxCandidates) {
        candidates.resize(maxCandidates);
    }
    return candidates;
}

}  // namespace railweave::logic
