#include <LR2_customir_api.h>
#include <cpr/api.h>
#include <cpr/bearer.h>
#include <cpr/cprtypes.h>
#include <cpr/response.h>
#include <cpr/timeout.h>
#include <cpr/user_agent.h>

#include <chrono>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>

using json = nlohmann::ordered_json;

// Technically hook version, but let's think of it as API version :^)
// Although as the time of writing this we send more fields than BokutachiHook.
static constexpr struct version
{
    int major = 2;
    int minor = 1;
    int patch = 2;
} version;
static constexpr auto&& USER_AGENT = "BokutachiIR_OpenLR2/2.1.2";

static struct
{
    std::filesystem::path thisDllDirectory;
    std::string tachiApiKey;
    std::string tachiUrlScoreSubmit;
    std::string tachiUrlBase; // derived from 'tachiUrlScoreSubmit'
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
    cpr::Response r = cpr::Get(cpr::Url{std::format("{}/api/v1/status", baseUrl)},
                               cpr::Timeout{std::chrono::seconds(5)}, cpr::Bearer{apiKey}, cpr::UserAgent{USER_AGENT});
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

    json scorePacket = {{"version", {{"major", version.major}, {"minor", version.minor}, {"patch", version.patch}}},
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
        cpr::Bearer{sState.tachiApiKey}, cpr::Body{reqBody}, cpr::UserAgent{USER_AGENT});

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
};
static std::expected<std::string, std::string> FetchSearchChart(std::string_view baseUrl, std::string_view hash)
{
    const bool hashIsCourse = hash.size() > 32;
    if (hashIsCourse)
        return std::unexpected(std::format("Tachi doesn't have course rankings (tried {})", hash));
    cpr::Response r = cpr::Get(cpr::Url{std::format("{}/api/v1/search/chart-hash?search={}", baseUrl, hash)},
                               cpr::Timeout{std::chrono::seconds(5)}, cpr::UserAgent{USER_AGENT});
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
        }};
    }
    catch (json::exception& e)
    {
        return std::unexpected(std::format("JSON exception: {}", e.what()));
    }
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
