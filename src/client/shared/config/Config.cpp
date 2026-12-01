#include "shared/config/Config.h"

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

#if defined(__ANDROID__)
#include <mod/amlmod.h>  // aml: AML's data and config folders
#endif

#include <algorithm>

#include "common/api/protocol/Protocol.h"
#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"

namespace coop {

ClientConfig& Cfg() {
    static ClientConfig cfg;
    return cfg;
}

bool ClientConfig::Load(const std::wstring& coopDirectory) {
    coopDir = coopDirectory;
    gameDir = ModuleDir(nullptr);
    iniPath = coopDir + L"coop.ini";
#if defined(__ANDROID__)
    // AML owns the folders: data under /sdcard/Android/data/<pkg>/, config beside AML's own ini
    coopDir = Utf8ToWide(std::string(aml->GetAndroidDataRootPath()) + "/coop/");
    iniPath = Utf8ToWide(std::string(aml->GetConfigPath()) + "/coop.ini");
#else
#if defined(_WIN32)
    // SACOOP_CONFIG=<file> (environment) selects another config: several game copies on one PC,
    // test setups. The command line is avoided because modloader chokes on unknown arguments.
    wchar_t env[MAX_PATH];
    DWORD envLen = GetEnvironmentVariableW(L"SACOOP_CONFIG", env, MAX_PATH);
    bool absolute = envLen > 1 && (env[1] == L':' || (env[0] == L'\\' && env[1] == L'\\'));  // tests keep theirs aside
    if (envLen > 0 && envLen < MAX_PATH) iniPath = absolute ? std::wstring(env) : coopDir + env;
    int argc = 0;
    if (wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i + 1 < argc; ++i)
            if (_wcsicmp(argv[i], L"-coopcfg") == 0) iniPath = coopDir + argv[i + 1];
        LocalFree(argv);
    }
#endif
#endif
    Ini ini;
    if (!ini.Load(iniPath)) return false;

    nickname = SanitizeNickname(ini.Get("player", "name", nickname));
    if (nickname.size() < 2) nickname = "Player";
    english = ToLower(ini.Get("player", "language", "ru")) == "en";  // configs made before the switch were Russian

    autoConnect = ini.GetBool("connect", "auto_connect", autoConnect);
    host = ini.Get("connect", "host", host);
    port = ini.GetInt("connect", "port", kDefaultPort);
    password = ini.Get("connect", "password", "");
    wantsHost = ToLower(ini.Get("connect", "mode", "join")) == "host";
    loadSlot = ini.GetInt("connect", "load_slot", 0);
    friendlyFire = ini.GetBool("connect", "friendly_fire", friendlyFire);
    partnerTeleport = ini.GetBool("connect", "partner_teleport", partnerTeleport);
    sharedLife = ini.GetBool("connect", "shared_life", sharedLife);
    dynamicDifficulty = ini.GetBool("connect", "dynamic_difficulty", dynamicDifficulty);
    maxPlayers = std::clamp(ini.GetInt("connect", "max_players", maxPlayers), 2, proto::kMaxPlayers);

    partnerBlip = ini.GetBool("game", "partner_blip", partnerBlip);
    markColour = ini.Get("game", "mark_colour", "");
    partnerArrow = ini.GetBool("game", "partner_arrow", partnerArrow);
    nameTags = ini.GetBool("game", "name_tags", nameTags);
    gps = ini.GetBool("game", "gps", gps);

    voiceEnabled = ini.GetBool("voice", "enabled", voiceEnabled);
    voiceKey = ini.GetInt("voice", "push_to_talk_key", voiceKey);
    voiceAlwaysOn = ini.GetBool("voice", "always_on", voiceAlwaysOn);
    voiceToggle = ini.GetBool("voice", "toggle", voiceToggle);
    voiceVolume = ini.GetFloat("voice", "volume", voiceVolume);
    micGain = ini.GetFloat("voice", "mic_gain", micGain);
    voiceProximity = ini.GetBool("voice", "proximity", voiceProximity);
    micDevice = ini.GetInt("voice", "mic_device", micDevice);
    speakerDevice = ini.GetInt("voice", "speaker_device", speakerDevice);

    chatKey = ini.GetInt("keys", "chat", chatKey);
    passengerKey = ini.GetInt("keys", "enter_as_passenger", passengerKey);
    playerListKey = ini.GetInt("keys", "player_list", playerListKey);

    debugOverlay = ini.GetBool("debug", "overlay", debugOverlay);
    cleanScreen = ini.GetBool("debug", "clean_screen", cleanScreen);
    verboseLog = ini.GetBool("debug", "verbose_log", verboseLog);
    forceRelay = ini.GetBool("debug", "force_relay", forceRelay);
    firewallPrompt = ini.GetBool("debug", "firewall_prompt", firewallPrompt);
    serverData = ini.Get("debug", "server_data", serverData);
    while (!serverData.empty() && (serverData.back() == '\\' || serverData.back() == '/')) serverData.pop_back();
    if (serverData.empty()) serverData = "server-data";  // a trailing backslash would escape the quote around it
    return true;
}

}  // namespace coop
