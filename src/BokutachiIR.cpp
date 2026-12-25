#include "BokutachiIR.hpp"

#include <LR2_customir_api.h>
#include <cpr/api.h>
#include <cpr/bearer.h>
#include <cpr/cprtypes.h>
#include <cpr/response.h>
#include <cpr/timeout.h>
#include <cpr/user_agent.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>
#include <version.hpp>

using json = nlohmann::ordered_json;
using std::size_t;
using std::uint64_t;

static std::string MakeUserAgent()
{
    return std::format("BokutachiIR_OpenLR2/{}.{}.{}", TachiOpenLR2::Version::MAJOR, TachiOpenLR2::Version::MINOR,
                       TachiOpenLR2::Version::PATCH);
}

static constexpr size_t SCORES_PER_PAGE = 100;
// We will do this many requests if necessary.
static constexpr size_t MAX_SCORE_PAGES_TO_LOAD = 10;

static struct
{
    std::filesystem::path thisDllDirectory;
    std::string tachiApiKey;
    std::string tachiUrlScoreSubmit;
    std::string tachiUrlBase;  // derived from 'tachiUrlScoreSubmit'
    std::string tachiUserName; // fetched from IR
    int tachiUserId;
} sState;

constexpr const char* lamps[6] = {"NO PLAY", "FAIL", "EASY", "NORMAL", "HARD", "FULL COMBO"};
constexpr const char* gauges[6] = {"GROOVE", "HARD", "HAZARD", "EASY", "P-ATTACK", "G-ATTACK"};
constexpr const char* gameModes[8] = {"7K", "5K", "14K", "10K", "9K"};
constexpr const char* randomModes[6] = {"NORAN", "MIRROR", "RAN", "S-RAN", "H-RAN", "ALLSCR"};

static void Logger(std::string_view message)
{
    std::println("[BokutachiIR] {}", message);
    (void)std::fflush(stdout);

    std::ofstream logFile(sState.thisDllDirectory / "Bokutachi.log", std::ios_base::app);
    const auto time = std::chrono::current_zone()->to_local(std::chrono::system_clock::now());
    logFile << std::format("[{:%d-%m-%Y %X}] {}\n", time, message);
}

static const char* OLR2_IR_API GetName()
{
    return "BokutachiIR";
}

// id is outside of this struct
struct TachiUser
{
    std::string name;
};
static std::expected<std::string, std::string> FetchUser(std::string_view baseUrl, std::string_view apiKey, int userId)
{
    cpr::Response r =
        cpr::Get(cpr::Url{std::format("{}/api/v1/users/{}", baseUrl, userId)}, cpr::Timeout{std::chrono::seconds(5)},
                 cpr::Bearer{apiKey}, cpr::UserAgent{MakeUserAgent()});
    if (r.error)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.error.message));
    if (r.status_code / 100 == 5)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.status_code));
    return std::move(r.text);
}
static std::expected<TachiUser, std::string> ParseUser(std::string_view s)
{
    TachiUser user{};
    try
    {
        json json = json::parse(s);
        user.name = json["body"]["username"];
    }
    catch (json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
    return user;
}

struct TachiPermissions
{
    bool submitScores;
};
struct TachiStatus
{
    std::optional<int> myId;
    TachiPermissions permissions{};
};
static std::expected<std::string, std::string> FetchStatus(std::string_view baseUrl, std::string_view apiKey)
{
    cpr::Response r =
        cpr::Get(cpr::Url{std::format("{}/api/v1/status", baseUrl)}, cpr::Timeout{std::chrono::seconds(5)},
                 cpr::Bearer{apiKey}, cpr::UserAgent{MakeUserAgent()});
    if (r.error)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.error.message));
    if (r.status_code / 100 == 5)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.status_code));
    return std::move(r.text);
}
static std::expected<TachiStatus, std::string> ParseStatus(std::string_view s)
{
    TachiStatus status{};
    try
    {
        json json = json::parse(s);
        status.myId = json["body"]["whoami"];
        for (auto& permission : json["body"]["permissions"])
            if (permission == "submit_score")
                status.permissions.submitScores = true;
    }
    catch (json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
    return status;
}

static bool OLR2_IR_API Login()
{
    try
    {
        json config;
        {
            std::ifstream conf(sState.thisDllDirectory / "BokutachiAuth.json");
            config = json::parse(conf);
        }
        sState.tachiUrlScoreSubmit = config.at("url");
        sState.tachiUrlBase =
            std::string_view{sState.tachiUrlScoreSubmit}.substr(0, sState.tachiUrlScoreSubmit.find_first_of('/', 8));
        sState.tachiApiKey = config.at("apiKey");
    }
    catch (const std::exception& e)
    {
        Logger(std::format("'BokutachiAuth.json' is missing or malformed: {}", e.what()));
        return false;
    }

    const auto statusAnswer = FetchStatus(sState.tachiUrlBase, sState.tachiApiKey);
    if (!statusAnswer)
    {
        Logger(std::format("failed to fetch Tachi status: {}", statusAnswer.error()));
        return false;
    }

    const auto status = ParseStatus(*statusAnswer);
    if (!status)
    {
        Logger(std::format("failed to parse Tachi status: {}", status.error()));
        return false;
    }

    if (!status->myId.has_value())
    {
        Logger("missing/unknown API Key in 'BokutachiAuth.json'");
        return false;
    }
    sState.tachiUserId = *status->myId;

    const auto userAnswer = FetchUser(sState.tachiUrlBase, sState.tachiApiKey, sState.tachiUserId);
    if (!userAnswer)
    {
        Logger(std::format("failed to fetch Tachi user: {}", userAnswer.error()));
        return false;
    }

    auto user = ParseUser(*userAnswer);
    if (!user)
    {
        Logger(std::format("failed to parse Tachi user: {}", user.error()));
        return false;
    }
    sState.tachiUserName = std::move(user->name);

    if (!status->permissions.submitScores)
    {
        Logger("API Key in 'BokutachiAuth.json' is missing 'submit_score' permission");
        return false;
    }

    return true;
}

static const char* GetKeymode(int keymode)
{
    switch (keymode)
    {
    case 7: return gameModes[0];
    case 5: return gameModes[1];
    case 14: return gameModes[2];
    case 10: return gameModes[3];
    case 9: return gameModes[4];
    default: return "INVALID";
    }
}

static std::string FormJSONString(const IRScoreV1& score)
{
    const bool isCourse = score.state.isCourse;
    const bool hashIsCourse = score.song.hash.length() > 32;

    const auto unixTimestamp =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());

    const std::string_view md5 = hashIsCourse ? std::string_view(score.song.hash).substr(32) : score.song.hash;

    json scorePacket = {{"version",
                         {{"major", TachiOpenLR2::Version::MAJOR},
                          {"minor", TachiOpenLR2::Version::MINOR},
                          {"patch", TachiOpenLR2::Version::PATCH}}},
                        {"unixTimestamp", unixTimestamp.count()},
                        {"md5", md5},
                        {"playerData",
                         {
                             {"autoScr", score.settings.assist[0] | score.settings.assist[1]},
                             {"dpFlip", nullptr},
                             {"gameMode", GetKeymode(score.state.keymode)},
                             {"random", randomModes[score.settings.random[0]]},
                             {"randomr", nullptr},
                             {"gauge", gauges[score.gaugeType]},
                             {"rseed", score.state.randomseed},
                         }},
                        {"scoreData",
                         {
                             {"pgreat", score.judgements_total.epg + score.judgements_total.lpg},
                             {"great", score.judgements_total.egr + score.judgements_total.lgr},
                             {"good", score.judgements_total.egd + score.judgements_total.lgd},
                             {"bad", score.judgements_total.ebd + score.judgements_total.lbd},
                             {"poor", score.judgements_total.epr + score.judgements_total.lpr},
                             {"maxCombo", score.max_combo},
                             {"exScore", score.exscore},
                             {"moneyScore", score.moneyscore},
                             {"notesTotal", score.state.notes_total},
                             {"notesPlayed", score.judgements_total.notes_played},
                             {"lamp", lamps[score.clearType]},
                             {"hpGraph", score.graphs.hp[score.gaugeType]},
                             {"extendedJudgements",
                              {{"epg", score.judgements_total.epg},
                               {"lpg", score.judgements_total.lpg},
                               {"egr", score.judgements_total.egr},
                               {"lgr", score.judgements_total.lgr},
                               {"egd", score.judgements_total.egd},
                               {"lgd", score.judgements_total.lgd},
                               {"ebd", score.judgements_total.ebd},
                               {"lbd", score.judgements_total.lbd},
                               {"epr", score.judgements_total.epr},
                               {"lpr", score.judgements_total.lpr},
                               {"cb", score.judgements_total.cb},
                               {"fast", score.judgements_total.fast},
                               {"slow", score.judgements_total.slow},
                               {"notesPlayed", score.judgements_total.notes_played}}},
                             {"extendedHpGraphs", nullptr},
                         }}};

    if (score.state.keymode == 10 || score.state.keymode == 14)
    {
        scorePacket["playerData"]["dpFlip"] = score.settings.dpflip == 1;
        scorePacket["playerData"]["randomr"] = randomModes[score.settings.random[1]];
    }

    if (!hashIsCourse && isCourse && score.clearType > 1)
        scorePacket["scoreData"]["lamp"] = lamps[0];

    if (!hashIsCourse)
    {
        // FIXME: scorePacket["scoreData"]["hpGraph"] is full of zeroes on dans, but Tachi expects it anyway. Fix that
        // on Tachi.
        // FIXME: same vein: make "easy" specifically optional on Tachi, then only put it into request `if (!isCourse)`.
        if (score.settings.m_gas)
            scorePacket["scoreData"]["extendedHpGraphs"] = {
                {"groove", score.graphs.hp[0]}, {"hard", score.graphs.hp[1]},    {"hazard", score.graphs.hp[2]},
                {"easy", score.graphs.hp[3]},   {"pattack", score.graphs.hp[4]}, {"gattack", score.graphs.hp[5]}};
    }

    return scorePacket.dump(4);
}

static SendScoreStatus OLR2_IR_API SendScore(const IRScoreV1& score)
{
    const std::string reqBody = FormJSONString(score);
    const std::string songName = std::format("{} {}", score.song.title, score.song.subtitle);
    const bool hashIsCourse = score.song.hash.length() > 32;

    if (score.settings.is_extra)
    {
        Logger("Score not sent - Extra mode enabled");
        return SendScoreStatus::Fail;
    }

    if (score.state.isNosave)
    {
        Logger("Score not sent - NO SAVE score");
        return SendScoreStatus::Fail;
    }

    cpr::Response r = cpr::Post(
        cpr::Url{hashIsCourse ? std::format("{}/course", sState.tachiUrlScoreSubmit) : sState.tachiUrlScoreSubmit},
        cpr::Timeout{std::chrono::seconds(30)}, cpr::Header{{"Content-Type", "application/json"}},
        cpr::Bearer{sState.tachiApiKey}, cpr::Body{reqBody}, cpr::UserAgent{MakeUserAgent()});

    // FIXME: OpenLR2 never notifies if all attempts failed and it never calls us again
    if (r.error)
    {
        Logger(std::format("Couldn't POST: {}", r.error.message));
        return SendScoreStatus::Retry;
    }
    if (r.status_code / 100 == 5)
    {
        Logger(std::format("Couldn't POST: {}", r.status_code));
        return SendScoreStatus::Retry;
    }

    try
    {
        json log = json::parse(r.text);
        if (!log["success"])
        {
            Logger(std::format("Score for {} !success: {}", songName, std::string(log["description"])));
            Logger(reqBody);
            return SendScoreStatus::Fail;
        }
    }
    catch (json::exception& e)
    {
        Logger(std::format("JSON exception: {}", e.what()));
    }

    if (r.status_code != 200)
    {
        Logger(std::format("Score for {} !=200: {}", songName, r.status_line));
        Logger(reqBody);
        return SendScoreStatus::Fail;
    }

    return SendScoreStatus::Ok;
}

struct TachiChart
{
    std::string id;
    std::string game;
    size_t notesTotal;
};
static std::expected<std::string, std::string> FetchSearchChart(std::string_view baseUrl, std::string_view hash)
{
    const bool hashIsCourse = hash.size() > 32;
    if (hashIsCourse)
        return std::unexpected(std::format("Tachi doesn't have course rankings (tried {})", hash));
    cpr::Response r = cpr::Get(cpr::Url{std::format("{}/api/v1/search/chart-hash?search={}", baseUrl, hash)},
                               cpr::Timeout{std::chrono::seconds(5)}, cpr::UserAgent{MakeUserAgent()});
    if (r.error)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.error.message));
    if (r.status_code / 100 == 5)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.status_code));
    return std::move(r.text);
}
static std::expected<std::optional<TachiChart>, std::string> ParseTachiSearchChart(std::string_view s)
{
    try
    {
        json log = json::parse(s);
        if (!log["success"])
            return std::unexpected(std::format("!success: {}", std::string(log["description"])));
        const auto& charts = log["body"]["charts"];
        if (charts.empty())
            return std::nullopt;
        return std::optional{TachiChart{
            .id = charts[0]["chartID"],
            .game = charts[0]["game"],
            .notesTotal = charts[0]["data"]["notecount"],
        }};
    }
    catch (json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
}

static std::expected<std::string, std::string> FetchPbs(std::string_view baseUrl, const TachiChart& chart, size_t page)
{
    const size_t firstRankingIndex = page * SCORES_PER_PAGE + 1;
    cpr::Response r = cpr::Get(cpr::Url{std::format("{}/api/v1/games/{}/charts/{}/pbs?startRanking={}", baseUrl,
                                                    chart.game, chart.id, firstRankingIndex)},
                               cpr::Timeout{std::chrono::seconds(5)});
    if (r.error)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.error.message));
    if (r.status_code / 100 == 5)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.status_code));
    return std::move(r.text);
}

static std::optional<openlr2::Lamp> TachiPbLampToLr2Clear(std::string_view s)
{
    if (s == "FAILED")
        return openlr2::Lamp::Fail;
    if (s == "ASSIST CLEAR")
        return openlr2::Lamp::Fail; // LR2 doesn't have assist-easy
    if (s == "EASY CLEAR")
        return openlr2::Lamp::Easy;
    if (s == "CLEAR")
        return openlr2::Lamp::Groove;
    if (s == "HARD CLEAR")
        return openlr2::Lamp::Hard;
    if (s == "EX HARD CLEAR")
        return openlr2::Lamp::Hard; // LR2 doesn't have ex-hard
    if (s == "FULL COMBO")
        return openlr2::Lamp::FullCombo;
    return std::nullopt;
}

static openlr2::IRRankPlayer ParseTachiDatumPb(const std::unordered_map<int, std::string>& names, size_t notesTotal,
                                               const json& pbJson) noexcept(false)
{
    openlr2::IRRankPlayer score;

    // Tachi doesn't support #RANDOM and all scores on a chart always have the same amount of notes.
    score.notes = static_cast<int>(notesTotal);

    if (auto name = names.find(pbJson["userID"]); name == names.end())
        score.name = "(missing username in answer)";
    else
        score.name = name->second;
    score.comment = {}; // PBs don't have these, only individual scores
    // nlohmann json is ass
    if (pbJson["timeAchieved"] == nullptr) // timeAchieved is nil|number
        score.timestamp = 0;
    else
        score.timestamp = static_cast<uint64_t>(pbJson["timeAchieved"]) / 1000;
    score.randomLayout = {};                       // We don't even send that :(
    score.randomOption = {};                       // PBs don't have these, only individual scores
    score.inputType = openlr2::InputType::Unknown; // PBs don't have these, only individual scores
    score.id = pbJson["userID"];
    score.playcount = 1; // unknown without additional requests
    score.clear = TachiPbLampToLr2Clear(std::string(pbJson["scoreData"]["lamp"])).value_or(openlr2::Lamp::NoPlay);
    // nlohmann json is ass. maxCombo is undefined|nil|number
    if (pbJson["scoreData"]["optional"].contains("maxCombo") && pbJson["scoreData"]["optional"]["maxCombo"] != nullptr)
        score.maxcombo = pbJson["scoreData"]["optional"]["maxCombo"];
    else
        score.maxcombo = 0;
    if (!pbJson["scoreData"]["judgements"].empty())
    {
        score.pg = pbJson["scoreData"]["judgements"]["pgreat"];
        score.gr = pbJson["scoreData"]["judgements"]["great"];
        score.gd = pbJson["scoreData"]["judgements"]["good"];
        score.bd = pbJson["scoreData"]["judgements"]["bad"];
        score.pr = pbJson["scoreData"]["judgements"]["poor"];
    }
    else
    { // garbage score
        score.gr = pbJson["scoreData"]["score"];
    }
    if (!pbJson["scoreData"]["optional"]["bp"].is_null())
        score.minbp = pbJson["scoreData"]["optional"]["bp"];
    score.gauge = openlr2::Gauge::Unknown; // PBs don't have these, only individual scores
    score.rseed = -1;                      // not used by Tachi
    score.dpflip = false;                  // not used by Tachi

    return score;
}

std::expected<TachiPbsAuxillaryInfo, std::string> ParseTachiPbs(std::string_view s, size_t notesTotal,
                                                                openlr2::IRRankResult& out)
{
    try
    {
        const auto pbsJson = json::parse(s);
        if (!pbsJson["success"])
            return std::unexpected(std::format("!success: {}", std::string(pbsJson["description"])));

        std::unordered_map<int, std::string> names;
        for (auto& userJson : pbsJson["body"]["users"])
            names.insert_or_assign(userJson["id"], userJson["username"]);

        size_t totalPlayers{};
        for (auto& pbJson : pbsJson["body"]["pbs"])
        {
            totalPlayers = pbJson["rankingData"]["outOf"];
            break; // iterate once - same value in all entries
        }

        for (auto& pbJson : pbsJson["body"]["pbs"])
            out.ranking.push_back(ParseTachiDatumPb(names, notesTotal, pbJson));

        return TachiPbsAuxillaryInfo{
            .totalPlayers = totalPlayers,
            .shouldTryNextPage = names.size() == SCORES_PER_PAGE,
        };
    }
    catch (const json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
}

static std::expected<std::string, std::string> FetchUserPb(std::string_view baseUrl, int userId,
                                                           const TachiChart& chart)
{
    cpr::Response r =
        cpr::Get(cpr::Url{std::format("{}/api/v1/users/{}/games/{}/pbs/{}", baseUrl, userId, chart.game, chart.id)},
                 cpr::Timeout{std::chrono::seconds(5)});
    if (r.error)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.error.message));
    if (r.status_code / 100 == 5)
        return std::unexpected(std::format("{} failed: {}", r.url.str(), r.status_code));
    return std::move(r.text);
}

struct TachiUserPb
{
    size_t myRank;
};
static std::expected<TachiUserPb, std::string> ParseTachiUserPb(std::string_view s)
{
    try
    {
        json userPbJson = json::parse(s);
        if (!userPbJson["success"])
            return std::unexpected(std::format("!success: {}", std::string(userPbJson["description"])));
        return TachiUserPb{.myRank = userPbJson["body"]["pb"]["rankingData"]["rank"]};
    }
    catch (json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
}

static std::filesystem::path MakeSearchChartCachePath(const std::filesystem::path& thisDllDirectory,
                                                      std::string_view hash)
{
    return (thisDllDirectory / "ChartCache" / hash).concat(".json");
}

static std::filesystem::path MakePbsCachePath(const std::filesystem::path& thisDllDirectory, std::string_view hash,
                                              size_t page)
{
    return (thisDllDirectory / "PbsCache" / hash).concat("-").concat(std::to_string(page)).concat(".json");
}

static std::filesystem::path MakeUserPbPath(const std::filesystem::path& thisDllDirectory, std::string_view hash,
                                            int userId)
{
    return (thisDllDirectory / "UserPbCache" / std::to_string(userId)).concat("-").concat(hash).concat(".json");
}

static std::expected<void, std::string> WriteFile(const std::filesystem::path& fp, std::string_view data)
{
    std::error_code ec;
    const std::filesystem::path directory = fp.parent_path();
    std::filesystem::create_directory(directory, ec);
    if (ec != std::errc{})
        return std::unexpected(std::format("failed to create file's parent directory: {}", ec.message()));
    auto ofs = std::ofstream(fp);
    ofs << data;
    if (!ofs.good())
        return std::unexpected("failed to write file");
    return {};
}

struct FileContents
{
    std::string contents;
    std::chrono::seconds lastModified;
};
// \retval std::nullopt ENOENT
static std::expected<std::optional<FileContents>, std::string> ReadFile(const std::filesystem::path& fp)
{
    std::error_code ec;
    const auto v = std::filesystem::last_write_time(fp, ec);
    if (ec == std::errc::no_such_file_or_directory)
        return std::nullopt;
    if (ec != std::errc{})
        return std::unexpected(std::format("failed to stat file '{}': {}", fp.string(), ec.message()));

    auto ifs = std::ifstream(fp);
    if (!ifs.good())
        return std::unexpected(std::format("failed to read file '{}'", fp.string()));

    std::stringstream ss;
    ss << ifs.rdbuf();
    return FileContents{.contents = ss.str(),
                        .lastModified = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::clock_cast<std::chrono::system_clock>(v).time_since_epoch())};
}

static std::expected<openlr2::GetStatus, std::string> ImplGetRankings(
    std::move_only_function<std::expected<std::optional<std::string>, std::string>(std::string_view baseUrl,
                                                                                   std::string_view songHash)>
        fetchSearchChart,
    std::move_only_function<std::expected<std::optional<FileContents>, std::string>(std::string_view baseUrl,
                                                                                    const TachiChart&, size_t page)>
        fetchPbs,
    std::move_only_function<std::expected<std::optional<FileContents>, std::string>(std::string_view baseUrl,
                                                                                    const TachiChart&, int userId)>
        fetchUserPb,
    std::string_view songHash, openlr2::IRRankResult& out)
{
    const auto chartAnswer = fetchSearchChart(sState.tachiUrlBase, songHash);
    if (!chartAnswer)
        return std::unexpected(std::format("failed to fetch Tachi chart ID: {}", chartAnswer.error()));
    if (!*chartAnswer)
        return openlr2::GetStatus::Fail; // ENOENT. Don't log, it would be too noisy.

    const auto chart = ParseTachiSearchChart(**chartAnswer);
    if (!chart)
        return std::unexpected(std::format("failed to parse Tachi chart ID: {}", chart.error()));
    if (!chart->has_value())
        return openlr2::GetStatus::Fail; // Chart explicitly not on Tachi. Don't log, it would be too noisy.

    struct LoopResult
    {
        uint64_t lastupdate;
        int totalPlayers;
    };
    std::optional<LoopResult> loopResult;
    bool fullSetOfData = false;
    for (size_t page = 0; page < MAX_SCORE_PAGES_TO_LOAD; page++)
    {
        const auto pbsAnswer = fetchPbs(sState.tachiUrlBase, **chart, page);
        if (!pbsAnswer)
            return std::unexpected(std::format("failed to fetch Tachi PBs (page {}): {}", page, pbsAnswer.error()));
        if (!*pbsAnswer)
            break; // ENOENT. Don't log, it would be too noisy.

        auto pbs = ParseTachiPbs((*pbsAnswer)->contents, (*chart)->notesTotal, out);
        if (!pbs)
            return std::unexpected(std::format("failed to parse Tachi PBs (page {}): {}", page, pbs.error()));

        if (loopResult.has_value())
            loopResult->lastupdate =
                std::min(loopResult->lastupdate, static_cast<uint64_t>((*pbsAnswer)->lastModified.count()));
        else
        {
            loopResult = LoopResult{
                .lastupdate = static_cast<uint64_t>((*pbsAnswer)->lastModified.count()),
                // Normally the same in all pages
                .totalPlayers = static_cast<int>(pbs->totalPlayers.value_or(0)),
            };
        }

        if (!pbs->shouldTryNextPage)
        {
            fullSetOfData = true;
            break;
        }
    }
    if (!loopResult.has_value() || loopResult->totalPlayers == 0)
        return openlr2::GetStatus::Fail;

    std::ranges::sort(out.ranking, std::ranges::greater{}, [](const openlr2::IRRankPlayer& score) {
        return std::pair{score.pg * 2 + score.gr,
                         std::numeric_limits<decltype(score.timestamp)>::max() - score.timestamp};
    });
    out.totalPlayer = loopResult->totalPlayers;
    out.totalPlaycount = {}; // Not in Tachi answer
    out.lastupdate = loopResult->lastupdate;

    if (fullSetOfData)
    {
        out.clearPlayers[0] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::NoPlay, &openlr2::IRRankPlayer::clear));
        out.clearPlayers[1] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::Fail, &openlr2::IRRankPlayer::clear));
        out.clearPlayers[2] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::Easy, &openlr2::IRRankPlayer::clear));
        out.clearPlayers[3] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::Groove, &openlr2::IRRankPlayer::clear));
        out.clearPlayers[4] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::Hard, &openlr2::IRRankPlayer::clear));
        out.clearPlayers[5] =
            static_cast<int>(std::ranges::count(out.ranking, openlr2::Lamp::FullCombo, &openlr2::IRRankPlayer::clear));
    }
    else
        // We only have a slice of data and Tachi doesn't return this separately
        out.clearPlayers = {};

    if (auto it = std::ranges::find(out.ranking, sState.tachiUserId, &openlr2::IRRankPlayer::id);
        it != std::ranges::end(out.ranking))
    {
        out.myRank = static_cast<int>(it - std::ranges::begin(out.ranking)) + 1;
    }
    else
    {
        auto userPbAnswer = fetchUserPb(sState.tachiUrlBase, **chart, sState.tachiUserId);
        if (!userPbAnswer)
            return std::unexpected(std::format("failed to fetch user PB: {}", userPbAnswer.error()));
        if (*userPbAnswer)
        {
            auto userPb = ParseTachiUserPb((*userPbAnswer)->contents);
            if (!userPb)
                return std::unexpected(std::format("failed to parse user PB: {}", userPb.error()));
            out.myRank = static_cast<int>((*userPb).myRank);
            out.lastupdate = std::min(out.lastupdate, static_cast<uint64_t>((*userPbAnswer)->lastModified.count()));
        }
    }

    return openlr2::GetStatus::Ok;
}

static openlr2::GetStatus OLR2_IR_API GetResultRank(const char* songHash, int reserved, openlr2::IRRankResult& out)
{
    (void)reserved;
    auto res = ImplGetRankings(
        [](std::string_view baseUrl,
           std::string_view songHash) -> std::expected<std::optional<std::string>, std::string> {
            auto answer = FetchSearchChart(baseUrl, songHash);
            if (!answer)
                return std::unexpected(std::format("failed to fetch chart search: {}", answer.error()));
            if (auto res = WriteFile(MakeSearchChartCachePath(sState.thisDllDirectory, songHash), *answer); !res)
                return std::unexpected(std::format("failed to write chart cache file: {}", res.error()));
            return std::optional{std::move(*answer)};
        },

        [songHash](std::string_view baseUrl, const TachiChart& chart,
                   size_t page) -> std::expected<std::optional<FileContents>, std::string> {
            const auto unixTimestamp =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());
            auto answer = FetchPbs(baseUrl, chart, page);
            if (!answer)
                return std::unexpected(std::format("failed to fetch PBs: {}", answer.error()));
            if (auto res = WriteFile(MakePbsCachePath(sState.thisDllDirectory, songHash, page), *answer); !res)
                return std::unexpected(std::format("failed to write PBs cache file (page {}): {}", page, res.error()));
            return std::optional{FileContents{.contents = std::move(*answer), .lastModified = unixTimestamp}};
        },
        [songHash](std::string_view baseUrl, const TachiChart& chart,
                   int userId) -> std::expected<std::optional<FileContents>, std::string> {
            const auto unixTimestamp =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());
            auto answer = FetchUserPb(baseUrl, userId, chart);
            if (!answer)
                return std::unexpected(std::format("failed to fetch user PB: {}", answer.error()));
            if (auto res = WriteFile(MakeUserPbPath(sState.thisDllDirectory, songHash, userId), *answer); !res)
                return std::unexpected(std::format("failed to write user PB cache file: {}", res.error()));
            return std::optional{FileContents{.contents = std::move(*answer), .lastModified = unixTimestamp}};
        },
        songHash, out);
    if (!res)
    {
        Logger(std::format("GetResultRank({}): failed to get rankings: {}", songHash, res.error()));
        return openlr2::GetStatus::Fail;
    }
    return *res;
}

static openlr2::GetStatus OLR2_IR_API RestoreCachedRank(const char* songHash, int reserved, openlr2::IRRankResult& out)
{
    (void)reserved;
    auto res = ImplGetRankings(
        [](std::string_view /*baseUrl*/, std::string_view songHash) {
            return ReadFile(MakeSearchChartCachePath(sState.thisDllDirectory, songHash))
                .transform([](std::optional<FileContents> file) {
                    return file.transform([](FileContents file) { return std::move(file.contents); });
                });
        },
        [songHash](std::string_view /*baseUrl*/, const TachiChart& /*chart*/, size_t page) {
            return ReadFile(MakePbsCachePath(sState.thisDllDirectory, songHash, page));
        },
        [songHash](std::string_view /*baseUrl*/, const TachiChart& /*chart*/, int userId) {
            return ReadFile(MakeUserPbPath(sState.thisDllDirectory, songHash, userId));
        },
        songHash, out);
    if (!res)
    {
        Logger(std::format("RestoreCachedRank({}): failed to get rankings: {}", songHash, res.error()));
        return openlr2::GetStatus::Fail;
    }
    return *res;
}

static std::string OLR2_IR_API GetWebRankingUrl(const char* hash)
{
    const auto answer = FetchSearchChart(sState.tachiUrlBase, hash);
    if (!answer)
    {
        Logger(std::format("GetWebRankingUrl({}): failed to fetch Tachi chart ID: {}", hash, answer.error()));
        return "";
    }
    const auto chart = ParseTachiSearchChart(*answer);
    if (!chart)
    {
        Logger(std::format("GetWebRankingUrl({}): failed to parse Tachi chart ID: {}", hash, chart.error()));
        Logger(std::format("Data was:\n{}", *answer));
        return "";
    }
    if (!chart->has_value())
        return ""; // Chart explicitly not on Tachi. Don't log, it would be too noisy.
    return std::format("{}/games/{}/charts/{}", sState.tachiUrlBase, (*chart)->game, (*chart)->id);
}

extern "C" OLR2_IR_EXPORT void OLR2_IR_API GetMethodTable(MethodTable& table)
{
    table.GetName = &GetName;
    table.LoginV1 = &Login;
    table.SendScoreV1 = &SendScore;
    table.GetResultRank = &GetResultRank;
    table.RestoreCachedRank = &RestoreCachedRank;
    table.GetWebRankingUrl = &GetWebRankingUrl;
}

#ifdef _WIN32
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH: {
        wchar_t modulePath[MAX_PATH]{};
        GetModuleFileNameW(hModule, modulePath, MAX_PATH);
        sState.thisDllDirectory = modulePath;
        sState.thisDllDirectory = sState.thisDllDirectory.parent_path();
        break;
    }

    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH: break;

    case DLL_PROCESS_DETACH:
        if (lpReserved != nullptr)
            break;
        break;
    }
    return TRUE;
}
#endif // _WIN32
