#include <LR2_customir_api.h>
#include <cpr/cpr.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <string_view>

using json = nlohmann::ordered_json;

// Technically hook version, but let's think of it as API version :^)
// Although as the time of writing this we send more fields than BokutachiHook.
static constexpr struct version
{
    int major = 2;
    int minor = 1;
    int patch = 2;
} version;

static std::filesystem::path path;
static std::string url;
static std::string urlDan;
static std::string apiKey;

constexpr const char* lamps[6] = {"NO PLAY", "FAIL", "EASY", "NORMAL", "HARD", "FULL COMBO"};
constexpr const char* gauges[6] = {"GROOVE", "HARD", "HAZARD", "EASY", "P-ATTACK", "G-ATTACK"};
constexpr const char* gameModes[8] = {"7K", "5K", "14K", "10K", "9K"};
constexpr const char* randomModes[6] = {"NORAN", "MIRROR", "RAN", "S-RAN", "H-RAN", "ALLSCR"};

static bool is_wine()
{
#ifdef _WIN32
    static const bool wine = []() {
        auto* ntdll = GetModuleHandle("ntdll");
        return ntdll != nullptr && static_cast<void*>(GetProcAddress(ntdll, "wine_get_version")) != nullptr;
    }();
    return wine;
#else
    return false;
#endif // _WIN32
}

static void Logger(std::string_view message)
{
    std::println("[BokutachiIR] {}", message);
    (void)fflush(stdout);

    std::ofstream logFile(path / "Bokutachi.log", std::ios_base::app);
    if (is_wine())
    {
        logFile << std::format("[{:%d-%m-%Y %X}] {}\n", std::chrono::system_clock::now(), message);
    }
    else
    {
        const auto time = std::chrono::current_zone()->to_local(std::chrono::system_clock::now());
        logFile << std::format("[{:%d-%m-%Y %X}] {}\n", time, message);
    }
}

static const char* OLR2_IR_API GetName()
{
    return "BokutachiIR";
}

// \retval true Good
static bool CheckTachiApi()
{
    std::string baseUrl = url.substr(0, url.find_first_of('/', 8));
    cpr::Response r =
        cpr::Get(cpr::Url{baseUrl + "/api/v1/status"}, cpr::Timeout{std::chrono::seconds(5)}, cpr::Bearer{apiKey});

    if (r.error.code != cpr::ErrorCode::OK)
    {
        Logger(std::format("Couldn't GET: {}", r.error.message));
        return false;
    }

    try
    {
        json json = json::parse(r.text);
        if (json["body"]["whoami"] == nullptr)
        {
            Logger("Missing/Unknown API Key in 'BokutachiAuth.json'.");
            return false;
        }

        bool permissionsGood = false;
        for (auto& permission : json["body"]["permissions"])
        {
            if (permission != "submit_score")
                continue;
            permissionsGood = true;
            break;
        }
        if (!permissionsGood)
        {
            Logger("API Key in BokutachiAuth.json is missing 'submit_score' permission.");
            return false;
        }
    }
    catch (json::exception& e)
    {
        Logger(std::format("JSON exception: {}", e.what()));
    }

    return true;
}

static bool OLR2_IR_API Login()
{
    try
    {
        json config;
        {
            std::ifstream conf(path / "BokutachiAuth.json");
            config = json::parse(conf);
        }
        url = config.at("url");
        urlDan = url + "/course";
        apiKey = config.at("apiKey");
    }
    catch (const std::exception& e)
    {
        Logger("'BokutachiAuth.json' is missing or malformed.");
        return false;
    }
    return CheckTachiApi();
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

    const std::chrono::seconds unixTimestamp =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch());

    const std::string md5 =
        hashIsCourse ? std::string(score.song.hash.begin() + 32, score.song.hash.end()) : score.song.hash;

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
    {
        scorePacket["scoreData"]["lamp"] = lamps[0];
    }

    if (score.settings.m_gas)
    {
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

    cpr::Response r =
        cpr::Post(cpr::Url{hashIsCourse ? urlDan : url}, cpr::Timeout{std::chrono::seconds(30)},
                  cpr::Header{{"Content-Type", "application/json"}}, cpr::Bearer{apiKey}, cpr::Body{reqBody});

    if (r.error.code != cpr::ErrorCode::OK || r.status_code / 100 == 5)
    {
        Logger(std::format("Couldn't POST: {}", r.error.message));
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

static std::string OLR2_IR_API GetWebRankingUrl(const char* songHash_)
{
    std::string_view hash{songHash_};
    const bool hashIsCourse = hash.size() > 32;
    if (hashIsCourse)
    {
        Logger("Tachi doesn't have course rankings");
        return "";
    }

    cpr::Response r = cpr::Get(cpr::Url{std::format("https://boku.tachi.ac/api/v1/search/chart-hash?search={}", hash)},
                               cpr::Timeout{std::chrono::seconds(5)});
    if (r.error.code != cpr::ErrorCode::OK || r.status_code / 100 == 5)
    {
        Logger(std::format("chart-hash request for {} failed: {}", hash, r.error.message));
        return "";
    }

    std::string chartId;
    std::string game;
    try
    {
        json log = json::parse(r.text);
        if (!log["success"])
        {
            Logger(std::format("chart-hash request for {} !success: {}", hash, std::string(log["description"])));
            return "";
        }
        chartId = log["body"]["charts"][0]["chartID"];
        game = log["body"]["charts"][0]["game"];
    }
    catch (json::exception& e)
    {
        Logger(std::format("chart-hash request for {} JSON exception: {}", hash, e.what()));
        return "";
    }

    return std::format("https://boku.tachi.ac/games/{}/charts/{}", game, chartId);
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
        path = modulePath;
        path = path.parent_path();
        break;
    }

    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH: break;

    case DLL_PROCESS_DETACH:
        if (lpReserved != nullptr)
        {
            break;
        }
        break;
    }
    return TRUE;
}
#endif // _WIN32
