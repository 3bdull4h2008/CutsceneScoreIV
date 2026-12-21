#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#include "LibertyAudioCoord.h"

namespace
{
    struct VolumeKeyframe
    {
        int timeMs = 0;
        float volume = 0.2f;
    };

    struct CueConfig
    {
        std::string section;
        std::string cutsceneName; // lowercase for matching
        std::string trackPath;    // relative to plugin dir or absolute
        float volume = 0.18f;
        int delayMs = 0;          // alias for InPointMs
        int outPointMs = 0;       // 0 = play until end; >0 = fade out at this exact cutscene time
        int trackStartMs = 0;     // seek inside track before playing
        int fadeInMs = 2500;
        int fadeOutMs = 3500;
        int lingerAfterEndMs = 0;
        std::string lingerUntil;  // Event-driven trigger: "combat", "wanted", "next_cutscene", "exit_interior", "enter_vehicle", "exit_vehicle"
        float maxLingerDistance = 0.0f; // >0 = auto-resolve if player moves farther than this many meters from scene origin
        float lowPassHz = 0.0f;   // 0 = disabled, e.g. 2800 = warm bed behind voice
        float resolveLowPassHz = 800.0f; // 0 = disabled; >0 = warm LPF close target during FadeOut
        float pitch = 1.0f;       // 0.65..1.25 (slower = deeper emotion, faster = adrenaline build)
        float endPitch = 0.0f;    // 0 = steady pitch; >0 = ultra-gradual smooth ramp across the ENTIRE cue
        int pitchRampMs = 0;      // 0 = auto (OutPointMs - InPointMs, or 25000ms default)
        bool playOnSkip = true;   // if cue has LingerUntil/LingerAfterEndMs, still start into linger on skip
        bool loop = false;
        bool muteGameMusic = true; // default: ease down GTA IV radio/music during cue
        int loopStartMs = 0;      // where crossfade loop jumps back to (ms)
        int loopEndMs = 0;        // 0 = auto-computed by AutoLoopSeam
        int loopCrossfadeMs = 0;  // e.g. 3500 = 3.5s equal-power dual-voice crossfade
        bool autoLoopSeam = true; // dynamically finds best rhythmic seam in C++
        std::string escalationTrack; // optional mission-exclusive action track when wanted hits
        int escalationStartMs = 0;
        float escalationVolume = 0.0f;
        float escalationPitch = 1.0f;
        int escalationFadeInMs = 1500;
        std::vector<VolumeKeyframe> keyframes; // optional breathing/swell keyframes (timeMs:vol)
    };

    struct Settings
    {
        bool enabled = true;
        float masterVolume = 1.0f;
        bool logCutscenes = true;
        bool pauseOnFocusLoss = true;
        bool skipLingerOnShortScene = true;
        bool muteGameMusic = true;          // mutes GTA IV radio/music while CutsceneScore plays
        bool scaleByGameMusicVolume = true; // scales MasterVolume by GTA IV's Music Volume slider (0..10)
        float dialogueVolumeMult = 0.42f;   // subtle atmosphere behind voices during cutscenes & conversations
        float dialogueLowPassHz = 1800.0f;  // warm vocal-pocket LPF during cutscenes & conversations
        float lingerLowPassHz = 4800.0f;    // recessed in-game mix ceiling during gameplay linger
        float evadingVolumeMult = 0.68f;    // ducking during flashing stars in escalated mission escapes
        float evadingLowPassHz = 1200.0f;   // deep muffled LPF during flashing stars
        float evadingPitchMult = 0.92f;
        float escapeFadePitch = 0.90f;
        float wastedFadePitch = 0.72f;
        float wastedLowPassHz = 700.0f;
        bool useTrackOutro = true;          // crossfade into the track's actual ending instead of abrupt mid-bar fade
        int outroTailMs = 7000;             // target duration of musical outro tail before trailing silence
        int defaultLingerCapMs = 180000;    // universal safety cap (3 min) so no cue ever sticks forever
        float defaultMaxLingerDistance = 80.0f; // universal spatial guard for non-driving aftermath cues
        int combatClearDelayMs = 15000;     // seconds without gunfire/wanted before escalated combat track resolves
        int shortSceneThresholdMs = 3500;
        int reloadKey = VK_F9;
        int toggleKey = VK_F10;
        int pollMs = 25;
    };

    std::string g_baseDir;
    std::string g_iniPath;
    std::string g_logPath;
    std::mutex g_mutex;

    Settings g_settings;
    std::vector<CueConfig> g_cues;

    const char* g_pszCutsceneName = nullptr;
    uint32_t* g_pCutsceneState = nullptr;
    bool* g_pMenuActive = nullptr;
    uint8_t* g_pLoadscreenShown = nullptr;
    float* g_pTimePassed = nullptr;
    int32_t* g_pMusicVolumePref = nullptr;
    int32_t* g_pRadioStationRaw = nullptr;
    int32_t* g_pPlayerInFocus = nullptr;
    uintptr_t* g_ppPlayers = nullptr;
    uint32_t g_offPlayerPed = 0x598;
    uint32_t g_offInVehFlags = 0x26C;
    uint32_t g_offPedShootFlags = 0x29C; // CPed + 0x29C, bit 0x08000000 = IS_CHAR_SHOOTING
    uint32_t g_offWantedLevel = 0x3F4; // *(pPed + 0x228) + 0x3F4
    uint32_t g_offPlayerState = 0x4E8; // CPlayerInfo + 0x4E8 (3=Wasted, 4=Busted)
    float* g_pInteriorBlend = nullptr;
    const uint8_t* g_pScriptConvObj = nullptr; // IS_SCRIPTED_CONVERSATION_ONGOING singleton (+0x08 active, +0x0A paused)
    int32_t* g_pWantedHudIdx = nullptr;
    uintptr_t* g_ppWantedHudArr = nullptr;
    bool g_fadeOutWasWasted = false;
    float g_currentPitch = 1.0f;
    bool g_gameMusicMutedByUs = false;
    int32_t g_savedGameMusicVol = -1;
    int32_t g_targetGameMusicVol = -1;
    std::chrono::steady_clock::time_point g_lastRadioStep{};
    LibertyAudioCoord g_coord;
    bool g_userOverrodeRadio = false;
    bool g_wasInVeh = false;
    std::chrono::steady_clock::time_point g_radioGraceUntil{};
    bool g_radioSecondOffPending = false;
    std::chrono::steady_clock::time_point g_radioSecondOffAt{};

    void TurnOffCarRadioOnce()
    {
        if (!g_pRadioStationRaw) return;
        int32_t* pRetune = g_pRadioStationRaw + 2; // audRadioAudioEntity + 0x80 (RETUNE_RADIO_TO_STATION_INDEX)
        __try { *pRetune = 255; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // Unified volume state (NEVER mixes ma_sound_set_volume with ma_sound_set_fade_in_milliseconds)
    float g_voiceVol[2] = { 0.0f, 0.0f };
    bool g_fadeInActive = false;
    std::chrono::steady_clock::time_point g_fadeInStart{};
    int g_fadeInDurationMs = 2000;
    float g_fadeInTargetVol = 0.2f;
    bool g_fadeOutActive = false;
    std::chrono::steady_clock::time_point g_fadeOutStart{};
    int g_fadeOutDurationMs = 2000;
    float g_fadeOutStartVol[2] = { 0.0f, 0.0f };

    std::atomic<bool> g_running{ false };
    std::thread g_worker;

    // Audio engine state (owned by worker thread)
    ma_engine g_engine{};
    bool g_engineReady = false;
    ma_sound g_sound{};
    bool g_soundLoaded = false;
    ma_sound g_soundB{};          // secondary voice for seamless crossfade looping
    bool g_soundBLoaded = false;
    int g_activeVoice = 0;        // 0 = g_sound, 1 = g_soundB
    bool g_xfadeActive = false;
    std::chrono::steady_clock::time_point g_xfadeStart{};
    int g_xfadeDurationMs = 3000;
    float g_xfadeFromVol = 0.2f;
    float g_xfadeTargetVol = 0.2f;
    struct TrackAnalysis
    {
        bool valid = false;
        int totalMs = 0;
        int trimStartMs = 0;
        int audioEndMs = 0;
    };

    ma_lpf_node g_lpfNode{};
    bool g_lpfReady = false;
    float g_lpfCurrentCutoff = 18000.0f;
    std::unordered_map<std::string, int> g_autoSeamCache; // trackPath|startMs|xfadeMs -> computed loopEndMs
    std::unordered_map<std::string, TrackAnalysis> g_trackAnalysisCache;
    bool g_outroActive = false;
    int g_outroEndMs = 0;

    std::string ToLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    std::string Trim(std::string s)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
        s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
        return s;
    }

    void LogLine(const std::string& msg)
    {
        if (g_logPath.empty()) return;
        std::ofstream f(g_logPath, std::ios::app);
        if (!f.is_open()) return;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char ts[32]{};
        std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d.%03d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        f << "[" << ts << "] " << msg << "\n";
    }

    uint8_t* FindPattern(const char* patternStr)
    {
        HMODULE mod = GetModuleHandleW(nullptr);
        if (!mod) return nullptr;

        auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(mod) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;

        std::vector<int> pat;
        std::istringstream iss(patternStr);
        std::string tok;
        while (iss >> tok)
        {
            if (tok == "?" || tok == "??")
                pat.push_back(-1);
            else
                pat.push_back(static_cast<int>(std::strtoul(tok.c_str(), nullptr, 16)));
        }
        if (pat.empty()) return nullptr;

        auto* base = reinterpret_cast<uint8_t*>(mod);
        size_t size = nt->OptionalHeader.SizeOfImage;
        if (size < pat.size()) return nullptr;

        for (size_t i = 0; i <= size - pat.size(); ++i)
        {
            bool match = true;
            for (size_t j = 0; j < pat.size(); ++j)
            {
                if (pat[j] != -1 && base[i + j] != static_cast<uint8_t>(pat[j]))
                {
                    match = false;
                    break;
                }
            }
            if (match)
                return base + i;
        }
        return nullptr;
    }

    template <typename T>
    bool SafeRead(const T* ptr, T& out)
    {
        if (!ptr) return false;
        __try
        {
            out = *ptr;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    size_t SafeCopyCString(const char* ptr, char* out, size_t maxLen)
    {
        if (!ptr || !out || maxLen == 0) return 0;
        size_t i = 0;
        __try
        {
            for (; i < maxLen; ++i)
            {
                char c = ptr[i];
                if (c == '\0') break;
                if (c < 32 || c > 126) return 0;
                out[i] = c;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
        out[i] = '\0';
        return i;
    }

    std::string SafeReadCString(const char* ptr, size_t maxLen = 64)
    {
        char buf[128]{};
        size_t n = std::min(maxLen, sizeof(buf) - 1);
        size_t len = SafeCopyCString(ptr, buf, n);
        return std::string(buf, len);
    }

    bool ParseBool(const std::string& val, bool fallback)
    {
        std::string l = ToLower(Trim(val));
        if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
        if (l == "0" || l == "false" || l == "no" || l == "off") return false;
        return fallback;
    }

    std::string ResolvePath(const std::string& p)
    {
        if (p.empty()) return {};
        if (p.size() >= 2 && p[1] == ':') return p;
        return g_baseDir + "\\" + p;
    }

    void LoadConfig()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        Settings newSettings;
        std::vector<CueConfig> newCues;

        std::ifstream f(g_iniPath);
        if (!f.is_open())
        {
            g_settings = newSettings;
            g_cues = std::move(newCues);
            LogLine("Config not found: " + g_iniPath + " (running in logger-only mode)");
            return;
        }

        std::string line;
        std::string section;
        std::unordered_map<std::string, std::unordered_map<std::string, std::string>> data;

        while (std::getline(f, line))
        {
            // Strip UTF-8 BOM if present
            if (line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
                line = line.substr(3);
            // Strip inline comments (; or //)
            size_t sc = line.find(';');
            if (sc != std::string::npos) line = line.substr(0, sc);
            size_t sl = line.find("//");
            if (sl != std::string::npos) line = line.substr(0, sl);

            line = Trim(line);
            if (line.empty()) continue;

            if (line.front() == '[' && line.back() == ']')
            {
                section = Trim(line.substr(1, line.size() - 2));
                continue;
            }
            size_t eq = line.find('=');
            if (eq == std::string::npos || section.empty()) continue;
            std::string key = ToLower(Trim(line.substr(0, eq)));
            std::string val = Trim(line.substr(eq + 1));
            data[section][key] = val;
        }

        if (auto it = data.find("SETTINGS"); it != data.end())
        {
            auto& s = it->second;
            if (s.count("enabled")) newSettings.enabled = ParseBool(s["enabled"], true);
            if (s.count("mastervolume")) newSettings.masterVolume = std::clamp(std::strtof(s["mastervolume"].c_str(), nullptr), 0.0f, 1.0f);
            if (s.count("logcutscenes")) newSettings.logCutscenes = ParseBool(s["logcutscenes"], true);
            if (s.count("pauseonfocusloss")) newSettings.pauseOnFocusLoss = ParseBool(s["pauseonfocusloss"], true);
            if (s.count("skiplingeronshortscene")) newSettings.skipLingerOnShortScene = ParseBool(s["skiplingeronshortscene"], true);
            if (s.count("mutegamemusic")) newSettings.muteGameMusic = ParseBool(s["mutegamemusic"], true);
            if (s.count("scalebygamemusicvolume")) newSettings.scaleByGameMusicVolume = ParseBool(s["scalebygamemusicvolume"], true);
            if (s.count("dialoguevolumemult")) newSettings.dialogueVolumeMult = std::clamp(std::strtof(s["dialoguevolumemult"].c_str(), nullptr), 0.15f, 1.0f);
            if (s.count("dialoguelowpasshz")) newSettings.dialogueLowPassHz = std::clamp(std::strtof(s["dialoguelowpasshz"].c_str(), nullptr), 600.0f, 18000.0f);
            if (s.count("lingerlowpasshz")) newSettings.lingerLowPassHz = std::clamp(std::strtof(s["lingerlowpasshz"].c_str(), nullptr), 1200.0f, 18000.0f);
            if (s.count("evadingvolumemult")) newSettings.evadingVolumeMult = std::clamp(std::strtof(s["evadingvolumemult"].c_str(), nullptr), 0.20f, 1.0f);
            if (s.count("evadinglowpasshz")) newSettings.evadingLowPassHz = std::clamp(std::strtof(s["evadinglowpasshz"].c_str(), nullptr), 400.0f, 16000.0f);
            if (s.count("evadingpitchmult")) newSettings.evadingPitchMult = std::clamp(std::strtof(s["evadingpitchmult"].c_str(), nullptr), 0.75f, 1.05f);
            if (s.count("escapefadepitch")) newSettings.escapeFadePitch = std::clamp(std::strtof(s["escapefadepitch"].c_str(), nullptr), 0.70f, 1.05f);
            if (s.count("wastedfadepitch")) newSettings.wastedFadePitch = std::clamp(std::strtof(s["wastedfadepitch"].c_str(), nullptr), 0.55f, 1.0f);
            if (s.count("wastedlowpasshz")) newSettings.wastedLowPassHz = std::clamp(std::strtof(s["wastedlowpasshz"].c_str(), nullptr), 300.0f, 4000.0f);
            if (s.count("usetrackoutro")) newSettings.useTrackOutro = ParseBool(s["usetrackoutro"], true);
            if (s.count("outrotailms")) newSettings.outroTailMs = std::clamp(std::atoi(s["outrotailms"].c_str()), 2500, 18000);
            if (s.count("defaultlingercapms")) newSettings.defaultLingerCapMs = std::clamp(std::atoi(s["defaultlingercapms"].c_str()), 15000, 600000);
            if (s.count("defaultmaxlingerdistance")) newSettings.defaultMaxLingerDistance = std::clamp(std::strtof(s["defaultmaxlingerdistance"].c_str(), nullptr), 0.0f, 1000.0f);
            if (s.count("combatcleardelayms")) newSettings.combatClearDelayMs = std::clamp(std::atoi(s["combatcleardelayms"].c_str()), 4000, 60000);
            if (s.count("shortscenethresholdms")) newSettings.shortSceneThresholdMs = std::clamp(std::atoi(s["shortscenethresholdms"].c_str()), 500, 15000);
            if (s.count("pollms")) newSettings.pollMs = std::clamp(std::atoi(s["pollms"].c_str()), 16, 200);
        }

        for (const auto& [secName, kv] : data)
        {
            if (ToLower(secName).rfind("cue", 0) != 0) continue;
            CueConfig cue;
            cue.section = secName;
            if (kv.count("cutscenename")) cue.cutsceneName = ToLower(Trim(kv.at("cutscenename")));
            if (kv.count("track")) cue.trackPath = ResolvePath(kv.at("track"));
            if (kv.count("volume")) cue.volume = std::clamp(std::strtof(kv.at("volume").c_str(), nullptr), 0.0f, 1.0f);
            if (kv.count("delayms")) cue.delayMs = std::max(0, std::atoi(kv.at("delayms").c_str()));
            if (kv.count("inpointms")) cue.delayMs = std::max(0, std::atoi(kv.at("inpointms").c_str()));
            if (kv.count("outpointms")) cue.outPointMs = std::max(0, std::atoi(kv.at("outpointms").c_str()));
            if (kv.count("trackstartms")) cue.trackStartMs = std::max(0, std::atoi(kv.at("trackstartms").c_str()));
            if (kv.count("lowpasshz")) cue.lowPassHz = std::max(0.0f, std::strtof(kv.at("lowpasshz").c_str(), nullptr));
            if (kv.count("resolvelowpasshz")) cue.resolveLowPassHz = std::clamp(std::strtof(kv.at("resolvelowpasshz").c_str(), nullptr), 0.0f, 18000.0f);
            if (kv.count("playonskip")) cue.playOnSkip = ParseBool(kv.at("playonskip"), true);
            if (kv.count("pitch"))
            {
                float pv = std::strtof(kv.at("pitch").c_str(), nullptr);
                cue.pitch = (pv > 0.0f) ? std::clamp(pv, 0.65f, 1.25f) : 1.0f;
            }
            if (kv.count("endpitch"))
            {
                float ep = std::strtof(kv.at("endpitch").c_str(), nullptr);
                cue.endPitch = (ep > 0.0f) ? std::clamp(ep, 0.65f, 1.25f) : 0.0f;
            }
            if (kv.count("pitchrampms")) cue.pitchRampMs = std::max(0, std::atoi(kv.at("pitchrampms").c_str()));
            if (kv.count("fadeinms")) cue.fadeInMs = std::clamp(std::atoi(kv.at("fadeinms").c_str()), 0, 30000);
            if (kv.count("fadeoutms")) cue.fadeOutMs = std::clamp(std::atoi(kv.at("fadeoutms").c_str()), 0, 30000);
            if (kv.count("lingerafterendms")) cue.lingerAfterEndMs = std::max(0, std::atoi(kv.at("lingerafterendms").c_str()));
            if (kv.count("lingeruntil"))
            {
                std::string lu = ToLower(Trim(kv.at("lingeruntil")));
                bool validTrig = (lu.empty() ||
                    lu.find("combat") != std::string::npos ||
                    lu.find("wanted") != std::string::npos ||
                    lu.find("next_cutscene") != std::string::npos ||
                    lu.find("exit_interior") != std::string::npos ||
                    lu.find("enter_vehicle") != std::string::npos ||
                    lu.find("exit_vehicle") != std::string::npos);
                if (validTrig)
                    cue.lingerUntil = lu;
                else
                {
                    LogLine("WARN: Unknown LingerUntil=\"" + lu + "\" in [" + cue.section + "] -> falling back to 15000ms timer.");
                    if (cue.lingerAfterEndMs == 0) cue.lingerAfterEndMs = 15000;
                }
            }
            if (kv.count("maxlingerdistance")) cue.maxLingerDistance = std::clamp(std::strtof(kv.at("maxlingerdistance").c_str(), nullptr), 0.0f, 1000.0f);
            if (kv.count("loop")) cue.loop = ParseBool(kv.at("loop"), false);
            if (kv.count("loopstartms")) cue.loopStartMs = std::max(0, std::atoi(kv.at("loopstartms").c_str()));
            if (kv.count("loopendms")) cue.loopEndMs = std::max(0, std::atoi(kv.at("loopendms").c_str()));
            if (kv.count("loopcrossfadems")) cue.loopCrossfadeMs = std::clamp(std::atoi(kv.at("loopcrossfadems").c_str()), 0, 15000);
            if (cue.loopEndMs > 0 && cue.loopEndMs <= cue.loopStartMs + cue.loopCrossfadeMs)
            {
                LogLine("WARN: Invalid LoopEndMs<=LoopStartMs+LoopCrossfadeMs in [" + cue.section + "] -> resetting LoopEndMs=0.");
                cue.loopEndMs = 0;
            }
            if (kv.count("autoloopseam")) cue.autoLoopSeam = ParseBool(kv.at("autoloopseam"), true);
            if (kv.count("escalationtrack")) cue.escalationTrack = ResolvePath(kv.at("escalationtrack"));
            if (kv.count("escalationstartms")) cue.escalationStartMs = std::max(0, std::atoi(kv.at("escalationstartms").c_str()));
            if (kv.count("escalationvolume")) cue.escalationVolume = std::clamp(std::strtof(kv.at("escalationvolume").c_str(), nullptr), 0.0f, 1.0f);
            if (kv.count("escalationpitch"))
            {
                float ep = std::strtof(kv.at("escalationpitch").c_str(), nullptr);
                cue.escalationPitch = (ep > 0.0f) ? std::clamp(ep, 0.65f, 1.25f) : 1.0f;
            }
            if (kv.count("escalationfadeinms")) cue.escalationFadeInMs = std::clamp(std::atoi(kv.at("escalationfadeinms").c_str()), 200, 15000);
            if (kv.count("mutegamemusic")) cue.muteGameMusic = ParseBool(kv.at("mutegamemusic"), true);
            if (kv.count("volumekeyframes"))
            {
                std::istringstream kss(kv.at("volumekeyframes"));
                std::string item;
                while (std::getline(kss, item, ','))
                {
                    size_t colon = item.find(':');
                    if (colon == std::string::npos) continue;
                    int tMs = std::max(0, std::atoi(Trim(item.substr(0, colon)).c_str()));
                    float v = std::clamp(std::strtof(Trim(item.substr(colon + 1)).c_str(), nullptr), 0.0f, 1.0f);
                    cue.keyframes.push_back({ tMs, v });
                }
                std::sort(cue.keyframes.begin(), cue.keyframes.end(),
                    [](const VolumeKeyframe& a, const VolumeKeyframe& b) { return a.timeMs < b.timeMs; });
            }

            if (!cue.cutsceneName.empty() && (!cue.trackPath.empty() || cue.volume == 0.0f))
                newCues.push_back(std::move(cue));
        }

        g_settings = newSettings;
        g_cues = std::move(newCues);
        LogLine("Config loaded. Enabled=" + std::to_string(g_settings.enabled) +
                " MasterVolume=" + std::to_string(g_settings.masterVolume) +
                " Cues=" + std::to_string(g_cues.size()));
    }

    bool WildcardMatch(const std::string& pattern, const std::string& text)
    {
        size_t pi = 0, ti = 0, star = std::string::npos, match = 0;
        while (ti < text.size())
        {
            if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti]))
            {
                ++pi; ++ti;
            }
            else if (pi < pattern.size() && pattern[pi] == '*')
            {
                star = pi++;
                match = ti;
            }
            else if (star != std::string::npos)
            {
                pi = star + 1;
                ti = ++match;
            }
            else
            {
                return false;
            }
        }
        while (pi < pattern.size() && pattern[pi] == '*') ++pi;
        return pi == pattern.size();
    }

    const CueConfig* FindCueForCutscene(const std::string& nameLower, const std::vector<CueConfig>& cues)
    {
        // Exact match always wins over wildcard matches
        for (const auto& c : cues)
        {
            if (c.cutsceneName == nameLower)
                return &c;
        }
        const CueConfig* best = nullptr;
        size_t bestLen = 0;
        for (const auto& c : cues)
        {
            if (c.cutsceneName.find('*') != std::string::npos || c.cutsceneName.find('?') != std::string::npos)
            {
                if (WildcardMatch(c.cutsceneName, nameLower) && c.cutsceneName.size() > bestLen)
                {
                    best = &c;
                    bestLen = c.cutsceneName.size();
                }
            }
        }
        return best;
    }

    bool IsGameWindowFocused()
    {
        HWND fg = GetForegroundWindow();
        if (!fg) return false;
        if (IsIconic(fg)) return false;
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        return fgPid == GetCurrentProcessId();
    }

    // Dynamically analyzes any audio file (MP3/WAV/FLAC) in memory to find the most seamless
    // rhythmic & loudness-matched crossfade loop endpoint (no hardcoded timestamps needed).
    int ComputeAutoLoopEndMs(const std::string& path, int loopStartMs, int xfadeMs)
    {
        std::string cacheKey = path + "|" + std::to_string(loopStartMs) + "|" + std::to_string(xfadeMs);
        if (auto it = g_autoSeamCache.find(cacheKey); it != g_autoSeamCache.end())
            return it->second;

        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 1, 22050);
        ma_decoder dec{};
        if (ma_decoder_init_file(path.c_str(), &dcfg, &dec) != MA_SUCCESS)
            return 0;

        constexpr ma_uint32 hopFrames = 1102; // ~50ms at 22050 Hz
        std::vector<float> buf(hopFrames);
        std::vector<float> env;
        env.reserve(4096);

        while (true)
        {
            ma_uint64 read = 0;
            ma_result r = ma_decoder_read_pcm_frames(&dec, buf.data(), hopFrames, &read);
            if (read == 0) break;
            double sq = 0.0;
            for (ma_uint64 i = 0; i < read; ++i)
                sq += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
            env.push_back(static_cast<float>(std::sqrt(sq / static_cast<double>(read))));
            if (r != MA_SUCCESS || read < hopFrames) break;
        }
        ma_decoder_uninit(&dec);

        int nHops = static_cast<int>(env.size());
        int stH = std::max(0, loopStartMs / 50);
        int xfH = std::max(10, xfadeMs / 50);
        if (nHops <= stH + xfH * 3)
            return 0;

        // Search between [start + 45% remaining] and [end - xfade] for highest rhythmic match
        int remH = nHops - stH;
        int loH = stH + std::max(xfH * 2, (remH * 45) / 100);
        int hiH = nHops - xfH - 1;
        if (loH >= hiH)
            return 0;

        double refMean = 0.0;
        for (int i = 0; i < xfH; ++i) refMean += env[stH + i];
        refMean /= xfH;
        double refNorm = 0.0;
        for (int i = 0; i < xfH; ++i)
        {
            double d = env[stH + i] - refMean;
            refNorm += d * d;
        }
        refNorm = std::sqrt(refNorm) + 1e-8;

        int bestEndH = hiH + xfH;
        double bestScore = -1e9;
        for (int h = loH; h < hiH; ++h)
        {
            double cMean = 0.0;
            for (int i = 0; i < xfH; ++i) cMean += env[h + i];
            cMean /= xfH;
            double dot = 0.0, cNorm = 0.0;
            for (int i = 0; i < xfH; ++i)
            {
                double a = env[stH + i] - refMean;
                double b = env[h + i] - cMean;
                dot += a * b;
                cNorm += b * b;
            }
            double corr = dot / (refNorm * (std::sqrt(cNorm) + 1e-8));
            double ldiff = std::fabs(refMean - cMean);
            double score = corr - 2.0 * ldiff;
            if (score > bestScore)
            {
                bestScore = score;
                bestEndH = h + xfH;
            }
        }

        int bestEndMs = bestEndH * 50;
        g_autoSeamCache[cacheKey] = bestEndMs;
        LogLine("AUTO-SEAM computed for " + path + ": loopStart=" + std::to_string(loopStartMs) +
                "ms -> loopEnd=" + std::to_string(bestEndMs) + "ms (score=" + std::to_string(bestScore) + ")");
        return bestEndMs;
    }

    // Analyzes start and end of an audio file to trim leading silence and find the real musical ending
    TrackAnalysis AnalyzeTrackEndpoints(const std::string& path)
    {
        if (auto it = g_trackAnalysisCache.find(path); it != g_trackAnalysisCache.end())
            return it->second;

        TrackAnalysis res{};
        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 1, 22050);
        ma_decoder dec{};
        if (ma_decoder_init_file(path.c_str(), &dcfg, &dec) != MA_SUCCESS)
            return res;

        constexpr ma_uint32 hopFrames = 1102; // ~50ms at 22050 Hz
        std::vector<float> buf(hopFrames);
        std::vector<float> env;
        env.reserve(4096);

        while (true)
        {
            ma_uint64 read = 0;
            ma_result r = ma_decoder_read_pcm_frames(&dec, buf.data(), hopFrames, &read);
            if (read == 0) break;
            double sq = 0.0;
            for (ma_uint64 i = 0; i < read; ++i)
                sq += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
            env.push_back(static_cast<float>(std::sqrt(sq / static_cast<double>(read))));
            if (r != MA_SUCCESS || read < hopFrames) break;
        }
        ma_decoder_uninit(&dec);

        int nHops = static_cast<int>(env.size());
        if (nHops < 40) return res;

        float peak = 0.0f;
        for (float v : env) peak = std::max(peak, v);
        if (peak < 1e-5f) return res;

        float thresh = peak * 0.008f; // ~ -42 dB relative to peak
        int firstH = 0;
        while (firstH < nHops && env[firstH] < thresh) ++firstH;
        int lastH = nHops - 1;
        while (lastH > firstH && env[lastH] < thresh) --lastH;

        res.valid = true;
        res.totalMs = nHops * 50;
        res.trimStartMs = (firstH > 3) ? (firstH - 1) * 50 : 0; // only trim if >150ms leading silence
        res.audioEndMs = std::min(res.totalMs, (lastH + 5) * 50); // +250ms natural decay tail
        g_trackAnalysisCache[path] = res;
        LogLine("TRACK ANALYSIS: " + path + " total=" + std::to_string(res.totalMs) +
                "ms trimStart=" + std::to_string(res.trimStartMs) +
                "ms audioEnd=" + std::to_string(res.audioEndMs) + "ms");
        return res;
    }

    ma_sound* ActiveSound() { return (g_activeVoice == 0) ? (g_soundLoaded ? &g_sound : nullptr) : (g_soundBLoaded ? &g_soundB : nullptr); }
    ma_sound* InactiveSound() { return (g_activeVoice == 0) ? (g_soundBLoaded ? &g_soundB : nullptr) : (g_soundLoaded ? &g_sound : nullptr); }

    float GetEffectiveMasterVolume(const Settings& s)
    {
        float vol = s.masterVolume;
        if (s.scaleByGameMusicVolume && g_pMusicVolumePref)
        {
            int32_t gameVol = -1;
            // Always use saved user volume while muted OR while easing back up (or if LibertyLiveAudio is muting)
            if ((g_gameMusicMutedByUs || g_targetGameMusicVol >= 0) && g_savedGameMusicVol >= 0)
                gameVol = g_savedGameMusicVol;
            else if (g_coord.IsLiveMutingRadio() && g_coord.GetSharedSavedMusicVol() >= 0)
                gameVol = g_coord.GetSharedSavedMusicVol();
            else
                SafeRead(g_pMusicVolumePref, gameVol);
            if (gameVol >= 0 && gameVol <= 10)
                vol *= (static_cast<float>(gameVol) / 10.0f);
        }
        return std::clamp(vol, 0.0f, 1.0f);
    }

    void SetGameMusicMuted(bool mute)
    {
        if (!g_pMusicVolumePref) return;
        int32_t cur = 0;
        if (!SafeRead(g_pMusicVolumePref, cur)) return;
        if (mute)
        {
            // Never overwrite g_savedGameMusicVol if a ramp/mute is already active
            if (!g_gameMusicMutedByUs && g_targetGameMusicVol < 0)
            {
                int32_t sharedSaved = g_coord.GetSharedSavedMusicVol();
                if (g_coord.IsLiveMutingRadio() && sharedSaved > 0)
                {
                    g_savedGameMusicVol = sharedSaved;
                }
                else
                {
                    if (cur <= 0) return; // User already has game music at 0 - don't touch it
                    g_savedGameMusicVol = cur;
                }
            }
            if (g_savedGameMusicVol > 0)
            {
                g_targetGameMusicVol = 0;
                g_gameMusicMutedByUs = true;
                g_coord.SetSharedSavedMusicVol(g_savedGameMusicVol);
                if (auto* cd = g_coord.Data())
                    InterlockedExchange(&cd->cutsceneMutedRadio, 1);
                g_lastRadioStep = std::chrono::steady_clock::now();
                LogLine("GAME MUSIC/RADIO EASING DOWN (saved=" + std::to_string(g_savedGameMusicVol) + ", cur=" + std::to_string(cur) + " -> 0)");
            }
        }
        else if (g_gameMusicMutedByUs)
        {
            g_gameMusicMutedByUs = false;
            if (auto* cd = g_coord.Data())
                InterlockedExchange(&cd->cutsceneMutedRadio, 0);
            if (!g_coord.IsLiveMutingRadio())
            {
                g_targetGameMusicVol = (g_savedGameMusicVol >= 0) ? g_savedGameMusicVol : cur;
                g_lastRadioStep = std::chrono::steady_clock::now();
                LogLine("GAME MUSIC/RADIO EASING UP (-> " + std::to_string(g_targetGameMusicVol) + ")");
            }
            else
            {
                g_targetGameMusicVol = -1;
            }
        }
    }

    template <typename T>
    bool SafeWrite(T* ptr, T val)
    {
        if (!ptr) return false;
        __try
        {
            *ptr = val;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // Immediately restores the player's real PREF_MUSIC_VOLUME (used on Pause Menu, Alt+F4, unload)
    void RestoreGameMusicImmediate()
    {
        if (!g_pMusicVolumePref) return;
        if (g_savedGameMusicVol >= 0)
            SafeWrite(g_pMusicVolumePref, g_savedGameMusicVol);
    }

    void UpdateGameMusicEase(std::chrono::steady_clock::time_point now, bool immediate = false)
    {
        if (!g_pMusicVolumePref || g_targetGameMusicVol < 0) return;
        int32_t cur = 0;
        if (!SafeRead(g_pMusicVolumePref, cur)) return;
        if (cur == g_targetGameMusicVol)
        {
            if (!g_gameMusicMutedByUs)
            {
                g_targetGameMusicVol = -1;
                g_savedGameMusicVol = -1;
            }
            return;
        }
        if (immediate)
        {
            SafeWrite(g_pMusicVolumePref, g_targetGameMusicVol);
            if (!g_gameMusicMutedByUs)
            {
                g_targetGameMusicVol = -1;
                g_savedGameMusicVol = -1;
            }
            return;
        }
        auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_lastRadioStep).count();
        if (dt >= 180) // smooth ~1.6s ramp across 0..9 ticks
        {
            g_lastRadioStep = now;
            if (cur > g_targetGameMusicVol) SafeWrite(g_pMusicVolumePref, cur - 1);
            else if (cur < g_targetGameMusicVol) SafeWrite(g_pMusicVolumePref, cur + 1);
        }
    }

    void SetVoiceVol(int idx, float v)
    {
        v = std::clamp(v, 0.0f, 1.0f);
        g_voiceVol[idx] = v;
        ma_sound* s = (idx == 0) ? (g_soundLoaded ? &g_sound : nullptr) : (g_soundBLoaded ? &g_soundB : nullptr);
        if (s) ma_sound_set_volume(s, v);
    }

    void UnloadSound()
    {
        SetGameMusicMuted(false);
        if (g_soundLoaded)
        {
            ma_sound_uninit(&g_sound);
            g_soundLoaded = false;
        }
        if (g_soundBLoaded)
        {
            ma_sound_uninit(&g_soundB);
            g_soundBLoaded = false;
        }
        g_activeVoice = 0;
        g_xfadeActive = false;
        g_fadeInActive = false;
        g_fadeOutActive = false;
        g_outroActive = false;
        g_outroEndMs = 0;
        g_voiceVol[0] = 0.0f;
        g_voiceVol[1] = 0.0f;
        if (g_lpfReady)
        {
            ma_lpf_node_uninit(&g_lpfNode, nullptr);
            g_lpfReady = false;
        }
    }

    bool StartCueTrack(const CueConfig& cue, float masterVol, bool muteRadio)
    {
        if (!g_engineReady) return false;
        UnloadSound();

        ma_result res = ma_sound_init_from_file(&g_engine, cue.trackPath.c_str(), MA_SOUND_FLAG_STREAM, nullptr, nullptr, &g_sound);
        if (res != MA_SUCCESS)
        {
            LogLine("ERROR: Failed to load track for [" + cue.section + "]: " + cue.trackPath + " (ma_result=" + std::to_string(static_cast<int>(res)) + ")");
            return false;
        }
        g_soundLoaded = true;
        g_activeVoice = 0;
        g_xfadeActive = false;

        bool needSecondaryVoice = (cue.loop && cue.loopCrossfadeMs > 0) || g_settings.useTrackOutro;
        if (needSecondaryVoice)
        {
            if (ma_sound_init_from_file(&g_engine, cue.trackPath.c_str(), MA_SOUND_FLAG_STREAM, nullptr, nullptr, &g_soundB) == MA_SUCCESS)
            {
                g_soundBLoaded = true;
                ma_sound_set_looping(&g_soundB, MA_FALSE);
                SetVoiceVol(1, 0.0f);
            }
        }

        // Always attach dynamic warmth low-pass filter so every cue gets a cinematic LPF close on resolution
        double initCut = (cue.lowPassHz >= 200.0f && cue.lowPassHz <= 18000.0f) ? static_cast<double>(cue.lowPassHz) : 18000.0;
        if (!g_lpfReady)
        {
            ma_node_graph* graph = ma_engine_get_node_graph(&g_engine);
            ma_uint32 ch = ma_engine_get_channels(&g_engine);
            ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
            ma_lpf_node_config cfg = ma_lpf_node_config_init(ch, sr, initCut, 2);
            if (ma_lpf_node_init(graph, &cfg, nullptr, &g_lpfNode) == MA_SUCCESS)
            {
                g_lpfReady = true;
                ma_node_attach_output_bus(&g_lpfNode, 0, ma_node_graph_get_endpoint(graph), 0);
            }
        }
        if (g_lpfReady)
        {
            ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                ma_engine_get_sample_rate(&g_engine), initCut, 2);
            ma_lpf_node_reinit(&lc, &g_lpfNode);
            g_lpfCurrentCutoff = static_cast<float>(initCut);
            ma_node_attach_output_bus(&g_sound, 0, &g_lpfNode, 0);
            if (g_soundBLoaded)
                ma_node_attach_output_bus(&g_soundB, 0, &g_lpfNode, 0);
        }

        // Seek inside track safely (trim leading silence if TrackStartMs == 0 and UseTrackOutro enabled)
        int effectiveStartMs = cue.trackStartMs;
        if (effectiveStartMs == 0 && g_settings.useTrackOutro)
        {
            TrackAnalysis ta = AnalyzeTrackEndpoints(cue.trackPath);
            if (ta.valid && ta.trimStartMs > 0)
                effectiveStartMs = ta.trimStartMs;
        }
        if (effectiveStartMs > 0)
        {
            ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
            ma_uint64 totalFrames = 0;
            ma_sound_get_length_in_pcm_frames(&g_sound, &totalFrames);
            ma_uint64 pcmFrame = (static_cast<ma_uint64>(effectiveStartMs) * sr) / 1000ULL;
            if (totalFrames > 0 && pcmFrame >= totalFrames)
            {
                LogLine("WARN: TrackStartMs exceeds track length in [" + cue.section + "], clamping to 0");
                pcmFrame = 0;
            }
            if (pcmFrame > 0)
                ma_sound_seek_to_pcm_frame(&g_sound, pcmFrame);
        }

        ma_sound_set_looping(&g_sound, (cue.loop && !(cue.loopCrossfadeMs > 0 && g_soundBLoaded)) ? MA_TRUE : MA_FALSE);
        float initPitch = std::clamp(cue.pitch, 0.65f, 1.25f);
        g_currentPitch = initPitch;
        g_fadeOutWasWasted = false;
        ma_sound_set_pitch(&g_sound, initPitch);
        if (g_soundBLoaded) ma_sound_set_pitch(&g_soundB, initPitch);
        float targetVol = std::clamp(cue.volume * masterVol, 0.0f, 1.0f);
        if (cue.fadeInMs > 0)
        {
            SetVoiceVol(0, 0.0f);
            g_fadeInActive = true;
            g_fadeInStart = std::chrono::steady_clock::now();
            g_fadeInDurationMs = cue.fadeInMs;
            g_fadeInTargetVol = targetVol;
        }
        else
        {
            SetVoiceVol(0, targetVol);
            g_fadeInActive = false;
        }

        if (muteRadio)
            SetGameMusicMuted(true);

        ma_sound_start(&g_sound);
        LogLine("PLAY [" + cue.section + "] track=" + cue.trackPath +
                " startMs=" + std::to_string(cue.trackStartMs) +
                " xfadeLoop=" + std::to_string(g_soundBLoaded ? cue.loopCrossfadeMs : 0) +
                "ms targetVol=" + std::to_string(targetVol));
        return true;
    }

    float EvalKeyframes(const std::vector<VolumeKeyframe>& kfs, long long timeMs, float fallback)
    {
        if (kfs.empty()) return fallback;
        if (timeMs <= kfs.front().timeMs) return kfs.front().volume;
        if (timeMs >= kfs.back().timeMs) return kfs.back().volume;
        for (size_t i = 0; i + 1 < kfs.size(); ++i)
        {
            if (timeMs >= kfs[i].timeMs && timeMs <= kfs[i + 1].timeMs)
            {
                float span = static_cast<float>(kfs[i + 1].timeMs - kfs[i].timeMs);
                float t = (span > 0.0f) ? static_cast<float>(timeMs - kfs[i].timeMs) / span : 1.0f;
                return kfs[i].volume + (kfs[i + 1].volume - kfs[i].volume) * t;
            }
        }
        return fallback;
    }

    void FadeOutCurrent(int fadeOutMs)
    {
        g_fadeInActive = false;
        g_xfadeActive = false;
        g_outroActive = false;
        if (fadeOutMs <= 0)
        {
            SetVoiceVol(0, 0.0f);
            SetVoiceVol(1, 0.0f);
            if (g_soundLoaded) ma_sound_stop(&g_sound);
            if (g_soundBLoaded) ma_sound_stop(&g_soundB);
            return;
        }
        g_fadeOutActive = true;
        g_fadeOutStart = std::chrono::steady_clock::now();
        g_fadeOutDurationMs = fadeOutMs;
        g_fadeOutStartVol[0] = g_voiceVol[0];
        g_fadeOutStartVol[1] = g_voiceVol[1];
    }

    // Crossfades into the track's actual musical ending instead of an abrupt mid-bar fade-out.
    // Returns true if outro resolve started (caller should not call FadeOutCurrent).
    bool TryStartOutroResolve(const CueConfig& cue, const Settings& settings, std::chrono::steady_clock::time_point now)
    {
        if (!settings.useTrackOutro || !g_soundLoaded) return false;
        TrackAnalysis ta = AnalyzeTrackEndpoints(cue.trackPath);
        if (!ta.valid || ta.totalMs < 12000) return false;

        int tailMs = std::clamp(settings.outroTailMs, 2500, ta.audioEndMs / 2);
        int outroStartMs = std::max(ta.trimStartMs, ta.audioEndMs - tailMs);
        if (ta.audioEndMs - outroStartMs < 2500) return false;

        ma_sound* cur = ActiveSound();
        if (!cur) return false;

        ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
        ma_uint64 curFrames = 0;
        ma_sound_get_cursor_in_pcm_frames(cur, &curFrames);
        int curMs = (sr > 0) ? static_cast<int>((curFrames * 1000ULL) / sr) : 0;

        // If already inside the outro region, simply disable looping and let it resolve naturally
        if (curMs >= outroStartMs && curMs < ta.audioEndMs - 800)
        {
            ma_sound_set_looping(cur, MA_FALSE);
            g_fadeInActive = false;
            g_xfadeActive = false;
            g_outroActive = true;
            g_outroEndMs = ta.audioEndMs;
            LogLine("OUTRO RESOLVE: already in outro (" + std::to_string(curMs) + "ms -> " + std::to_string(ta.audioEndMs) + "ms)");
            return true;
        }

        ma_sound* next = InactiveSound();
        if (!next) return false;

        ma_uint64 outroFrame = (static_cast<ma_uint64>(outroStartMs) * sr) / 1000ULL;
        ma_sound_stop(next);
        ma_sound_set_looping(next, MA_FALSE);
        ma_sound_seek_to_pcm_frame(next, outroFrame);

        float curPitch = ma_sound_get_pitch(cur);
        ma_sound_set_pitch(next, curPitch);

        g_fadeInActive = false;
        g_xfadeFromVol = g_voiceVol[g_activeVoice];
        g_xfadeTargetVol = std::max(0.05f, g_voiceVol[g_activeVoice]);
        g_xfadeDurationMs = 1800;
        g_xfadeStart = now;
        g_xfadeActive = true;

        int nextIdx = (g_activeVoice == 0) ? 1 : 0;
        SetVoiceVol(nextIdx, 0.0f);
        ma_sound_start(next);
        g_activeVoice = nextIdx;
        g_outroActive = true;
        g_outroEndMs = ta.audioEndMs;
        LogLine("OUTRO RESOLVE: crossfading into track ending (" + std::to_string(outroStartMs) + "ms -> " + std::to_string(ta.audioEndMs) + "ms)");
        return true;
    }

    void PauseAllVoices(bool pause)
    {
        for (ma_sound* s : { g_soundLoaded ? &g_sound : nullptr, g_soundBLoaded ? &g_soundB : nullptr })
        {
            if (!s) continue;
            if (pause)
                ma_sound_stop(s);
            else if (s == ActiveSound())
                ma_sound_start(s);
        }
    }

    void WorkerLoop()
    {
        using clock = std::chrono::steady_clock;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

        if (ma_engine_init(nullptr, &g_engine) == MA_SUCCESS)
        {
            g_engineReady = true;
            LogLine("miniaudio initialized");
        }
        else
        {
            LogLine("ERROR: Failed to initialize miniaudio engine.");
        }

        // Wait briefly for game patterns to be ready in memory
        for (int attempt = 0; attempt < 20 && g_running.load(); ++attempt)
        {
            if (!g_pszCutsceneName)
            {
                if (auto* p = FindPattern("68 ? ? ? ? E8 ? ? ? ? 83 C4 ? 85 C0 0F 85 ? ? ? ? F3 0F 10 3D"))
                    g_pszCutsceneName = *reinterpret_cast<const char* const*>(p + 1);
            }
            if (!g_pCutsceneState)
            {
                if (auto* p = FindPattern("83 3D ? ? ? ? ? 75 ? 83 F8 ? 75 ? F3 0F 10 05 ? ? ? ? EB"))
                    g_pCutsceneState = *reinterpret_cast<uint32_t**>(p + 2);
            }
            if (!g_pMenuActive)
            {
                if (auto* p = FindPattern("80 3D ? ? ? ? ? 74 4B E8 ? ? ? ? 84 C0"))
                    g_pMenuActive = *reinterpret_cast<bool**>(p + 2);
            }
            if (!g_pLoadscreenShown)
            {
                if (auto* p = FindPattern("80 3D ? ? ? ? ? 53 56 8A FA"))
                    g_pLoadscreenShown = *reinterpret_cast<uint8_t**>(p + 2);
            }
            if (!g_pTimePassed)
            {
                if (auto* p = FindPattern("F3 0F 5C 05 ? ? ? ? 0F 2F D0 76 ? 5F"))
                    g_pTimePassed = *reinterpret_cast<float**>(p + 4);
            }
            if (!g_pMusicVolumePref)
            {
                // Unhooked direct audio-engine read of PREF_MUSIC_VOLUME:
                // movd xmm0, [PREF_MUSIC_VOLUME]; cmp dword ptr [...], 1
                if (auto* p = FindPattern("66 0F 6E 05 ? ? ? ? 83 3D ? ? ? ? 01"))
                    g_pMusicVolumePref = *reinterpret_cast<int32_t**>(p + 4);
                else if (auto* p2 = FindPattern("C7 05 ? ? ? ? 09 00 00 00 C7 05 ? ? ? ?"))
                    g_pMusicVolumePref = *reinterpret_cast<int32_t**>(p2 + 2);
            }
            if (!g_pRadioStationRaw)
            {
                if (auto* p = FindPattern("A1 ? ? ? ? 83 F8 18 7C 06 B8 10 00 00 00 C3"))
                    g_pRadioStationRaw = *reinterpret_cast<int32_t**>(p + 1);
            }
            if (!g_pPlayerInFocus || !g_ppPlayers)
            {
                if (auto* p = FindPattern("8B 44 24 04 85 C0 75 18 A1"))
                {
                    g_pPlayerInFocus = *reinterpret_cast<int32_t**>(p + 9);
                    g_ppPlayers = *reinterpret_cast<uintptr_t**>(p + 21);
                    g_offPlayerPed = *reinterpret_cast<uint32_t*>(p + 34);
                }
            }
            if (auto* pVeh = FindPattern("8B 44 24 04 85 C0 75 15 A1 ? ? ? ? 83 F8 FF 75 04 33 C0 EB 07"))
                g_offInVehFlags = *reinterpret_cast<uint32_t*>(pVeh + 41);
            if (!g_pInteriorBlend)
                if (auto* p = FindPattern("F3 0F 11 05 ? ? ? ? F3 0F 10 4F"))
                    g_pInteriorBlend = *reinterpret_cast<float**>(p + 4);
            if (!g_pScriptConvObj)
                if (auto* p = FindPattern("B9 ? ? ? ? E8 ? ? ? ? 84 C0 74 11 B9 ? ? ? ? E8 ? ? ? ? 84 C0 75 03 B0 01 C3 32 C0 C3"))
                    g_pScriptConvObj = *reinterpret_cast<const uint8_t* const*>(p + 1);
            if (!g_pWantedHudIdx || !g_ppWantedHudArr)
            {
                if (auto* p = FindPattern("8B 0D ? ? ? ? 53 8B 0C 8D ? ? ? ? 32 DB"))
                {
                    g_pWantedHudIdx = *reinterpret_cast<int32_t**>(p + 2);
                    g_ppWantedHudArr = *reinterpret_cast<uintptr_t**>(p + 10);
                }
            }
            if (g_pszCutsceneName && g_pCutsceneState && g_pMenuActive)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }

        LogLine(std::string("Pattern scan: cutsceneName=") + (g_pszCutsceneName ? "OK" : "MISS") +
                " cutsceneState=" + (g_pCutsceneState ? "OK" : "MISS") +
                " menuActive=" + (g_pMenuActive ? "OK" : "MISS") +
                " timePassed=" + (g_pTimePassed ? "OK" : "MISS") +
                " scriptConv=" + (g_pScriptConvObj ? "OK" : "MISS") +
                " musicVolPref=" + (g_pMusicVolumePref ? "OK" : "MISS"));

        bool wasActive = false;
        bool wasPaused = false;
        bool wasMenuActive = false;
        bool cuePending = false;
        bool cuePlaying = false;
        bool lingering = false;
        bool fadingOut = false;

        std::string activeName;
        CueConfig activeCue;
        clock::time_point sceneStart{};
        clock::time_point lingerEnd{};
        clock::time_point fadeOutEnd{};
        bool prevReloadPressed = false;
        bool prevTogglePressed = false;
        bool mutedByUser = false;

        bool lingerSawInterior = false;
        bool lingerSawInVeh = false;
        bool interiorExitPending = false;
        bool wasScriptedConv = false;
        bool handoffToWanted = false;
        bool escalated = false;
        bool escWantedClearing = false;
        bool escSawWanted = false;
        clock::time_point escWantedClearTime{};
        clock::time_point escLastCombatTime{};
        float lingerOriginX = 0.0f, lingerOriginY = 0.0f, lingerOriginZ = 0.0f;
        bool hasLingerOrigin = false;
        clock::time_point interiorExitSince{};
        clock::time_point lingerStart{};
        clock::time_point pausedAt{};

        while (g_running.load())
        {
            Settings settings;
            std::vector<CueConfig> cues;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                settings = g_settings;
                cues = g_cues;
            }

            // Hot reload INI (default F9)
            bool focused = IsGameWindowFocused();
            bool reloadPressed = focused && ((GetAsyncKeyState(settings.reloadKey) & 0x8000) != 0);
            if (reloadPressed && !prevReloadPressed)
            {
                LogLine("Hot-reloading CutsceneScoreIV.ini...");
                LoadConfig();
            }
            prevReloadPressed = reloadPressed;

            // Live mute/unmute toggle (default F10)
            bool togglePressed = focused && ((GetAsyncKeyState(settings.toggleKey) & 0x8000) != 0);
            if (togglePressed && !prevTogglePressed)
            {
                mutedByUser = !mutedByUser;
                LogLine(std::string("User mute toggle (F10): ") + (mutedByUser ? "MUTED" : "ACTIVE"));
                if (g_soundLoaded && (cuePlaying || lingering))
                {
                    if (mutedByUser)
                    {
                        PauseAllVoices(true);
                        SetGameMusicMuted(false); // let radio ease back up when user mutes our mod
                    }
                    else if (!wasPaused)
                    {
                        PauseAllVoices(false);
                        if (settings.muteGameMusic && activeCue.muteGameMusic)
                            SetGameMusicMuted(true);
                    }
                }
            }
            prevTogglePressed = togglePressed;

            uint32_t state = 0;
            SafeRead(g_pCutsceneState, state);
            bool menuActive = false;
            SafeRead(g_pMenuActive, menuActive);
            uint8_t loadFlag = 0;
            bool isLoading = SafeRead(g_pLoadscreenShown, loadFlag) && (loadFlag != 0);

            // Cleanly cancel any active linger/cue if player loads a savegame / hits loading screen
            if (isLoading && (lingering || cuePlaying || fadingOut || cuePending || escalated))
            {
                LogLine("LOADING SCREEN DETECTED -> Cleanly stopping active cue/linger.");
                UnloadSound();
                cuePending = false;
                cuePlaying = false;
                lingering = false;
                escalated = false;
                escWantedClearing = false;
                fadingOut = false;
                activeName.clear();
            }

            // GTA V-style Smart Car Radio during post-cutscene linger:
            // Keep PREF_MUSIC_VOLUME unlocked so mouse/keyboard/controller radio wheel ALWAYS works
            // On entering a car during linger, retune car radio to OFF (255) once so tension plays;
            // if the player manually tunes ANY station -> yield score; turn radio OFF / exit -> resume
            bool inVeh = false;
            bool isShooting = false;
            bool hasPlayerPos = false;
            float playerX = 0.0f, playerY = 0.0f, playerZ = 0.0f;
            int32_t rawStation = 0x18;
            int32_t curWanted = 0;
            bool isWastedOrBusted = false;
            float curInterior = 0.0f;
            if (g_pInteriorBlend)
            {
                float ib = 0.0f;
                if (SafeRead(g_pInteriorBlend, ib) && std::isfinite(ib))
                    curInterior = std::clamp(ib, 0.0f, 1.0f);
            }
            if (g_pPlayerInFocus && g_ppPlayers && g_pRadioStationRaw)
            {
                int32_t fidx = -1;
                uintptr_t pInfo = 0, pPed = 0, pPedInfo = 0, pMat = 0;
                uint8_t vf = 0;
                uint32_t shootFlags = 0;
                int32_t pState = 0;
                if (SafeRead(g_pPlayerInFocus, fidx) && fidx >= 0 && fidx < 32 &&
                    SafeRead(g_ppPlayers + fidx, pInfo) && pInfo >= 0x10000)
                {
                    if (SafeRead(reinterpret_cast<const int32_t*>(pInfo + g_offPlayerState), pState))
                        isWastedOrBusted = (pState == 3 || pState == 4);
                    if (SafeRead(reinterpret_cast<const uintptr_t*>(pInfo + g_offPlayerPed), pPed) && pPed >= 0x10000)
                    {
                        if (SafeRead(reinterpret_cast<const uint8_t*>(pPed + g_offInVehFlags), vf))
                            inVeh = (vf & 4) != 0;
                        if (SafeRead(reinterpret_cast<const uint32_t*>(pPed + g_offPedShootFlags), shootFlags))
                            isShooting = (shootFlags & 0x08000000u) != 0;
                        if (SafeRead(reinterpret_cast<const uintptr_t*>(pPed + 0x20), pMat) && pMat >= 0x10000)
                        {
                            float px = 0, py = 0, pz = 0;
                            if (SafeRead(reinterpret_cast<const float*>(pMat + 0x30), px) &&
                                SafeRead(reinterpret_cast<const float*>(pMat + 0x34), py) &&
                                SafeRead(reinterpret_cast<const float*>(pMat + 0x38), pz) &&
                                std::isfinite(px) && std::isfinite(py) && std::isfinite(pz))
                            {
                                playerX = px; playerY = py; playerZ = pz;
                                hasPlayerPos = true;
                            }
                        }
                        if (SafeRead(reinterpret_cast<const uintptr_t*>(pPed + 0x228), pPedInfo) && pPedInfo >= 0x10000)
                        {
                            int32_t w = 0;
                            if (SafeRead(reinterpret_cast<const int32_t*>(pPedInfo + g_offWantedLevel), w) && w >= 0 && w <= 6)
                                curWanted = w;
                        }
                    }
                }
                SafeRead(g_pRadioStationRaw, rawStation);
            }
            bool radioOn = (rawStation >= 0 && rawStation < 0x18 && rawStation != 0x10);
            bool wantedFlashing = false;
            if (curWanted >= 1 && g_pWantedHudIdx && g_ppWantedHudArr)
            {
                int32_t widx = -1;
                uintptr_t hudObj = 0;
                uint32_t flashFlag = 0;
                if (SafeRead(g_pWantedHudIdx, widx) && widx >= 0 && widx < 32 &&
                    SafeRead(g_ppWantedHudArr + widx, hudObj) && hudObj >= 0x10000 &&
                    SafeRead(reinterpret_cast<const uint32_t*>(hudObj + 0x5C), flashFlag))
                {
                    wantedFlashing = (flashFlag != 0);
                }
            }
            uint8_t convAct = 0, convPau = 0;
            bool isScriptedConv = g_pScriptConvObj &&
                SafeRead(g_pScriptConvObj + 0x08, convAct) && convAct != 0 &&
                (!SafeRead(g_pScriptConvObj + 0x0A, convPau) || convPau == 0);
            if (isScriptedConv != wasScriptedConv)
            {
                if (settings.logCutscenes && (cuePlaying || lingering))
                    LogLine(std::string("SCRIPTED CONVERSATION -> ") + (isScriptedConv ? "ducking score" : "restoring score"));
                wasScriptedConv = isScriptedConv;
            }
            auto nowCheck = clock::now();
            if (!lingering)
            {
                g_userOverrodeRadio = false;
                g_radioSecondOffPending = false;
                g_wasInVeh = inVeh;
            }
            else if (!inVeh)
            {
                if (g_userOverrodeRadio)
                {
                    g_userOverrodeRadio = false;
                    LogLine("EXITED VEHICLE -> Resuming mission linger score.");
                }
                g_radioSecondOffPending = false;
                g_wasInVeh = false;
            }
            else
            {
                if (!g_wasInVeh)
                {
                    g_wasInVeh = true;
                    g_userOverrodeRadio = false;
                    if (settings.muteGameMusic && activeCue.muteGameMusic)
                    {
                        TurnOffCarRadioOnce();
                        g_radioSecondOffPending = true;
                        g_radioSecondOffAt = nowCheck + std::chrono::milliseconds(1100);
                        g_radioGraceUntil = nowCheck + std::chrono::milliseconds(2200);
                        LogLine("ENTERED VEHICLE DURING LINGER -> Car radio set to OFF (2-stage boot guard, wheel unlocked).");
                    }
                }
                else
                {
                    if (g_radioSecondOffPending && nowCheck >= g_radioSecondOffAt)
                    {
                        g_radioSecondOffPending = false;
                        if (settings.muteGameMusic && activeCue.muteGameMusic)
                            TurnOffCarRadioOnce();
                    }
                    if (nowCheck >= g_radioGraceUntil)
                    {
                        if (radioOn && !g_userOverrodeRadio)
                        {
                            g_userOverrodeRadio = true;
                            LogLine("PLAYER TUNED RADIO -> Yielding mission linger score.");
                        }
                        else if (!radioOn && g_userOverrodeRadio)
                        {
                            g_userOverrodeRadio = false;
                            LogLine("PLAYER TURNED RADIO OFF -> Resuming mission linger score.");
                        }
                    }
                }
            }

            bool shouldPause = menuActive || mutedByUser || (lingering && g_userOverrodeRadio) || (settings.pauseOnFocusLoss && !focused);

            // In FusionFix cutscenecam.ixx, ms_State >= 8 && ms_State <= 11 indicates active cutscene playback
            bool isActive = (state >= 8 && state <= 11);
            std::string curName = isActive ? Trim(SafeReadCString(g_pszCutsceneName)) : std::string{};
            std::string curNameLower = ToLower(curName);

            auto now = clock::now();

            // Detect cutscene start or change
            if (isActive && (!wasActive || curNameLower != ToLower(activeName)))
            {
                if (wasActive && settings.logCutscenes)
                {
                    auto durMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                    LogLine("CUTSCENE END: \"" + activeName + "\" duration=" + std::to_string(durMs) + "ms");
                }

                // Smoothly retire previous sound on new cutscene (NEVER hard-cut!)
                if (g_soundLoaded)
                {
                    lingering = false;
                    escalated = false;
                    escWantedClearing = false;
                    interiorExitPending = false;
                    handoffToWanted = false;
                    if (!g_outroActive && !fadingOut)
                    {
                        FadeOutCurrent(2200);
                        fadingOut = true;
                        fadeOutEnd = now + std::chrono::milliseconds(2250);
                        LogLine("NEW CUTSCENE -> Smoothly fading out previous cue (2200ms)");
                    }
                }

                activeName = curName;
                sceneStart = now;
                cuePending = false;
                if (!g_soundLoaded)
                {
                    cuePlaying = false;
                    lingering = false;
                    fadingOut = false;
                }

                if (settings.logCutscenes)
                    LogLine("CUTSCENE START: \"" + activeName + "\" (state=" + std::to_string(state) + ")");

                if (settings.enabled && !curNameLower.empty())
                {
                    if (const CueConfig* cue = FindCueForCutscene(curNameLower, cues))
                    {
                        if (cue->volume <= 0.0f || cue->trackPath.empty())
                        {
                            LogLine("MUTED/SKIPPED CUE: [" + cue->section + "] for \"" + activeName + "\"");
                        }
                        else
                        {
                            activeCue = *cue;
                            cuePending = true;
                            LogLine("MATCHED CUE: [" + activeCue.section + "] delay=" + std::to_string(activeCue.delayMs) + "ms");
                        }
                    }
                }
            }
            // Detect cutscene end (normal end OR skip)
            else if (!isActive && wasActive)
            {
                auto durMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                bool hasGameplayBridge = (!activeCue.lingerUntil.empty() || activeCue.lingerAfterEndMs > 0);
                bool likelySkipped = settings.skipLingerOnShortScene && (durMs < settings.shortSceneThresholdMs);
                if (settings.logCutscenes)
                    LogLine("CUTSCENE END: \"" + activeName + "\" duration=" + std::to_string(durMs) + "ms" + (likelySkipped ? " (short/skipped)" : ""));

                // If the player skipped a cutscene that bridges into gameplay (PlayOnSkip=1),
                // start the gameplay score immediately and enter LingerUntil instead of dropping it
                if (cuePending && hasGameplayBridge && activeCue.playOnSkip && settings.enabled && !isLoading && !isWastedOrBusted)
                {
                    cuePending = false;
                    float effMaster = GetEffectiveMasterVolume(settings);
                    // Pass muteRadio=false because we are entering gameplay linger (keep radio wheel unlocked)
                    cuePlaying = StartCueTrack(activeCue, effMaster, false);
                    if (cuePlaying)
                    {
                        LogLine("CUTSCENE SKIPPED -> Starting gameplay-bridging cue [" + activeCue.section + "] directly into linger!");
                        if (inVeh && settings.muteGameMusic && activeCue.muteGameMusic)
                        {
                            TurnOffCarRadioOnce();
                            g_radioSecondOffPending = true;
                            g_radioSecondOffAt = now + std::chrono::milliseconds(1100);
                            g_radioGraceUntil = now + std::chrono::milliseconds(2200);
                        }
                    }
                }
                else
                {
                    cuePending = false;
                }

                if (cuePlaying && g_soundLoaded && !g_outroActive && !fadingOut)
                {
                    if (hasGameplayBridge)
                    {
                        lingering = true;
                        lingerStart = now;
                        lingerSawInterior = (curInterior > 0.35f);
                        lingerSawInVeh = inVeh;
                        interiorExitPending = false;
                        hasLingerOrigin = hasPlayerPos;
                        if (hasPlayerPos)
                        {
                            lingerOriginX = playerX;
                            lingerOriginY = playerY;
                            lingerOriginZ = playerZ;
                        }
                        bool isDriveCue = (activeCue.lingerUntil.find("exit_vehicle") != std::string::npos);
                        int capMs = (activeCue.lingerAfterEndMs > 0) ? activeCue.lingerAfterEndMs
                            : (isDriveCue ? 600000 : settings.defaultLingerCapMs);
                        lingerEnd = now + std::chrono::milliseconds(capMs);
                        // Unlock PREF_MUSIC_VOLUME immediately on linger so car radio wheel works 100% natively
                        RestoreGameMusicImmediate();
                        SetGameMusicMuted(false);
                        LogLine("LINGER START: trigger=\"" + (activeCue.lingerUntil.empty() ? "timer" : activeCue.lingerUntil) +
                                "\" cap=" + std::to_string(capMs) + "ms (radio wheel unlocked)");
                    }
                    else if (likelySkipped)
                    {
                        FadeOutCurrent(900);
                        fadingOut = true;
                        fadeOutEnd = now + std::chrono::milliseconds(950);
                    }
                    else
                    {
                        if (!TryStartOutroResolve(activeCue, settings, now))
                        {
                            FadeOutCurrent(activeCue.fadeOutMs);
                            fadingOut = true;
                            fadeOutEnd = now + std::chrono::milliseconds(activeCue.fadeOutMs + 100);
                        }
                    }
                }
                activeName.clear();
            }

            // Pause Menu protection: IMMEDIATELY restore real PREF_MUSIC_VOLUME when ESC menu opens
            // so GTA IV NEVER saves 0 to settings.cfg, and pick up any manual slider change on resume
            if (menuActive != wasMenuActive)
            {
                if (menuActive)
                {
                    if (g_gameMusicMutedByUs || g_targetGameMusicVol >= 0)
                        RestoreGameMusicImmediate();
                }
                else
                {
                    // Player closed Pause Menu: read any new Music Volume they may have set
                    int32_t newPref = -1;
                    if (g_pMusicVolumePref && SafeRead(g_pMusicVolumePref, newPref) && newPref >= 0 && newPref <= 10)
                    {
                        if (g_gameMusicMutedByUs)
                        {
                            g_savedGameMusicVol = newPref;
                            if (newPref > 0)
                            {
                                g_targetGameMusicVol = 0;
                                g_lastRadioStep = now;
                            }
                            else
                            {
                                g_gameMusicMutedByUs = false;
                                g_targetGameMusicVol = -1;
                            }
                        }
                        else if (g_targetGameMusicVol >= 0)
                        {
                            g_savedGameMusicVol = newPref;
                            g_targetGameMusicVol = -1;
                        }
                    }
                    // Prevent ESC Music Volume 0->9 toggle from waking car radio and tripping radio override
                    if (lingering && inVeh && !g_userOverrodeRadio && settings.muteGameMusic && activeCue.muteGameMusic)
                    {
                        TurnOffCarRadioOnce();
                        g_radioSecondOffPending = true;
                        g_radioSecondOffAt = now + std::chrono::milliseconds(1100);
                        g_radioGraceUntil = now + std::chrono::milliseconds(2200);
                    }
                }
                wasMenuActive = menuActive;
            }

            // Pause / resume sync (ESC menu, Alt+Tab, Windows key, F10 mute)
            if (shouldPause != wasPaused)
            {
                if (shouldPause)
                {
                    pausedAt = now;
                }
                else
                {
                    auto pauseDur = now - pausedAt;
                    g_fadeInStart += pauseDur;
                    g_fadeOutStart += pauseDur;
                    g_xfadeStart += pauseDur;
                    lingerEnd += pauseDur;
                    lingerStart += pauseDur;
                    interiorExitSince += pauseDur;
                    escLastCombatTime += pauseDur;
                    escWantedClearTime += pauseDur;
                    fadeOutEnd += pauseDur;
                }
                if (g_soundLoaded && (cuePlaying || lingering))
                    PauseAllVoices(shouldPause);
                wasPaused = shouldPause;
            }

            // Start delayed cue synced to cutscene audio timePassed when available
            if (settings.enabled && isActive && cuePending && !shouldPause)
            {
                auto wallElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                float timePassedSec = 0.0f;
                bool hasTime = SafeRead(g_pTimePassed, timePassedSec) && timePassedSec > 0.01f && timePassedSec < 3600.0f;
                long long effectiveMs = hasTime ? static_cast<long long>(timePassedSec * 1000.0f) : wallElapsedMs;
                if (effectiveMs >= activeCue.delayMs)
                {
                    cuePending = false;
                    float effMaster = GetEffectiveMasterVolume(settings);
                    cuePlaying = StartCueTrack(activeCue, effMaster, settings.muteGameMusic && activeCue.muteGameMusic);
                }
            }

            // Slow-bloom cinema Ease-In (imperceptible whisper start -> gradual bloom)
            // Ducks smoothly during cutscenes, in-gameplay scripted conversations, AND flashing-stars evasion
            bool dialogueActive = isActive || isScriptedConv;
            bool isEscEvading = escalated && wantedFlashing;
            float dialogueScale = dialogueActive ? settings.dialogueVolumeMult : 1.0f;
            float evadeScale = isEscEvading ? settings.evadingVolumeMult : 1.0f;
            float liveTargetVol = std::clamp(activeCue.volume * GetEffectiveMasterVolume(settings) * dialogueScale * evadeScale, 0.0f, 1.0f);

            if (g_fadeInActive && !shouldPause && !g_fadeOutActive)
            {
                auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_fadeInStart).count();
                float p = (g_fadeInDurationMs > 0) ? std::clamp(static_cast<float>(el) / static_cast<float>(g_fadeInDurationMs), 0.0f, 1.0f) : 1.0f;
                // Cubic + smoothstep blend: first 40% stays ultra-subtle so player notices music only after it has bloomed
                float smooth = p * p * (3.0f - 2.0f * p);
                float eased = 0.55f * (p * p * p) + 0.45f * smooth;
                SetVoiceVol(g_activeVoice, liveTargetVol * eased);
                if (p >= 1.0f) g_fadeInActive = false;
            }
            else if (cuePlaying && !shouldPause && !g_fadeOutActive && !g_xfadeActive && !g_outroActive && g_soundLoaded && activeCue.keyframes.empty())
            {
                // Continuously sync live volume to GTA IV Music Volume slider & cutscene/linger dialogue duck
                float nextV = g_voiceVol[g_activeVoice] + (liveTargetVol - g_voiceVol[g_activeVoice]) * 0.08f;
                SetVoiceVol(g_activeVoice, nextV);
            }

            // Dynamic vocal-pocket & evading LPF
            if (g_lpfReady && cuePlaying && !shouldPause && !g_fadeOutActive)
            {
                float cueCap = (activeCue.lowPassHz >= 200.0f) ? activeCue.lowPassHz : settings.lingerLowPassHz;
                float targetCut = dialogueActive ? std::min(cueCap, settings.dialogueLowPassHz) : cueCap;
                if (isEscEvading)
                    targetCut = std::min(targetCut, settings.evadingLowPassHz);
                if (std::fabs(targetCut - g_lpfCurrentCutoff) > 35.0f)
                {
                    g_lpfCurrentCutoff += (targetCut - g_lpfCurrentCutoff) * 0.08f;
                    ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                        ma_engine_get_sample_rate(&g_engine), static_cast<double>(g_lpfCurrentCutoff), 2);
                    ma_lpf_node_reinit(&lc, &g_lpfNode);
                }
            }

            // Smooth software Ease-Out + Cinematic Resolution Tail (warm LPF close so music dissolves naturally)
            if (g_fadeOutActive && !shouldPause)
            {
                auto el = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_fadeOutStart).count();
                float p = (g_fadeOutDurationMs > 0) ? std::clamp(static_cast<float>(el) / static_cast<float>(g_fadeOutDurationMs), 0.0f, 1.0f) : 1.0f;
                float easedOut = 1.0f - (p * p * (3.0f - 2.0f * p));
                SetVoiceVol(0, g_fadeOutStartVol[0] * easedOut);
                SetVoiceVol(1, g_fadeOutStartVol[1] * easedOut);

                if (g_lpfReady && (g_fadeOutWasWasted || (g_fadeOutDurationMs >= 1500 && activeCue.resolveLowPassHz > 0.0f)))
                {
                    float startCut = (activeCue.lowPassHz >= 200.0f) ? activeCue.lowPassHz : 14000.0f;
                    float endCut = g_fadeOutWasWasted ? settings.wastedLowPassHz : activeCue.resolveLowPassHz;
                    float targetCut = endCut + (startCut - endCut) * (easedOut * easedOut);
                    if (std::fabs(targetCut - g_lpfCurrentCutoff) > 35.0f)
                    {
                        g_lpfCurrentCutoff = targetCut;
                        ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, ma_engine_get_channels(&g_engine),
                            ma_engine_get_sample_rate(&g_engine), static_cast<double>(g_lpfCurrentCutoff), 2);
                        ma_lpf_node_reinit(&lc, &g_lpfNode);
                    }
                }
                if (g_fadeOutWasWasted)
                {
                    float targetP = settings.wastedFadePitch;
                    g_currentPitch += (targetP - g_currentPitch) * 0.08f;
                    if (g_soundLoaded) ma_sound_set_pitch(&g_sound, g_currentPitch);
                    if (g_soundBLoaded) ma_sound_set_pitch(&g_soundB, g_currentPitch);
                }
                if (p >= 1.0f) g_fadeOutActive = false;
            }

            // Smooth gradual ease-in / ease-out for GTA IV's own radio/music volume (paused while ESC menu open)
            if (!menuActive)
                UpdateGameMusicEase(now, false);

            // Update active equal-power cosine crossfade (cos^2 + sin^2 = 1 -> zero volume dip)
            if (g_xfadeActive && !shouldPause && !fadingOut)
            {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - g_xfadeStart).count();
                float p = (g_xfadeDurationMs > 0) ? std::clamp(static_cast<float>(elapsed) / static_cast<float>(g_xfadeDurationMs), 0.0f, 1.0f) : 1.0f;
                constexpr float kHalfPi = 1.57079632679f;
                int prevIdx = (g_activeVoice == 0) ? 1 : 0;
                SetVoiceVol(g_activeVoice, g_xfadeTargetVol * std::sin(p * kHalfPi));
                SetVoiceVol(prevIdx, g_xfadeFromVol * std::cos(p * kHalfPi));
                if (p >= 1.0f)
                {
                    if (ma_sound* prev = InactiveSound()) ma_sound_stop(prev);
                    g_xfadeActive = false;
                }
            }

            // Dual-voice Seamless Equal-Power Crossfade Loop (with dynamic AutoLoopSeam)
            if (settings.enabled && cuePlaying && !fadingOut && !g_outroActive && !shouldPause && !g_xfadeActive && g_soundBLoaded && activeCue.loop && activeCue.loopCrossfadeMs > 0)
            {
                if (ma_sound* cur = ActiveSound())
                {
                    if (activeCue.loopEndMs == 0 && activeCue.autoLoopSeam)
                    {
                        int computed = ComputeAutoLoopEndMs(activeCue.trackPath, activeCue.loopStartMs, activeCue.loopCrossfadeMs);
                        if (computed > activeCue.loopStartMs + activeCue.loopCrossfadeMs)
                            activeCue.loopEndMs = computed;
                        else
                            activeCue.autoLoopSeam = false;
                    }
                    ma_uint64 cursor = 0, len = 0;
                    ma_sound_get_cursor_in_pcm_frames(cur, &cursor);
                    ma_sound_get_length_in_pcm_frames(cur, &len);
                    ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
                    ma_uint64 endFrame = (activeCue.loopEndMs > 0)
                        ? std::min(len, (static_cast<ma_uint64>(activeCue.loopEndMs) * sr) / 1000ULL)
                        : len;
                    ma_uint64 xfadeFrames = (static_cast<ma_uint64>(activeCue.loopCrossfadeMs) * sr) / 1000ULL;
                    if (endFrame > xfadeFrames && cursor >= (endFrame - xfadeFrames))
                    {
                        if (ma_sound* next = InactiveSound())
                        {
                            ma_uint64 startFrame = (static_cast<ma_uint64>(activeCue.loopStartMs) * sr) / 1000ULL;
                            ma_sound_stop(next);
                            ma_sound_seek_to_pcm_frame(next, startFrame);
                            g_xfadeFromVol = g_voiceVol[g_activeVoice];
                            g_xfadeTargetVol = std::clamp(activeCue.volume * GetEffectiveMasterVolume(settings), 0.0f, 1.0f);
                            g_xfadeDurationMs = activeCue.loopCrossfadeMs;
                            g_xfadeStart = now;
                            g_xfadeActive = true;
                            int nextIdx = (g_activeVoice == 0) ? 1 : 0;
                            SetVoiceVol(nextIdx, 0.0f);
                            ma_sound_start(next);
                            g_activeVoice = nextIdx;
                            LogLine("EQUAL-POWER CROSSFADE LOOP -> voice " + std::to_string(g_activeVoice) + " (" + std::to_string(activeCue.loopCrossfadeMs) + "ms)");
                        }
                    }
                }
            }

            // Dynamic Pitch for Escalation Evading / Outro Relief
            if (settings.enabled && cuePlaying && !fadingOut && !shouldPause && g_soundLoaded && (escalated || g_outroActive))
            {
                float targetP = activeCue.pitch;
                if (g_outroActive) targetP = std::min(targetP, settings.escapeFadePitch);
                else if (isEscEvading) targetP *= settings.evadingPitchMult;
                targetP = std::clamp(targetP, 0.65f, 1.25f);
                if (std::fabs(targetP - g_currentPitch) > 0.002f)
                {
                    g_currentPitch += (targetP - g_currentPitch) * 0.04f;
                    ma_sound_set_pitch(&g_sound, g_currentPitch);
                    if (g_soundBLoaded) ma_sound_set_pitch(&g_soundB, g_currentPitch);
                }
            }

            // Ultra-gradual full-cue Pitch Ramp (Pitch -> EndPitch smoothly across the entire scene)
            if (settings.enabled && cuePlaying && !fadingOut && !g_outroActive && !shouldPause && g_soundLoaded && activeCue.endPitch > 0.0f)
            {
                auto wallElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                float timePassedSec = 0.0f;
                bool hasTime = isActive && SafeRead(g_pTimePassed, timePassedSec) && timePassedSec > 0.01f && timePassedSec < 3600.0f;
                long long effectiveMs = hasTime ? static_cast<long long>(timePassedSec * 1000.0f) : wallElapsedMs;
                long long sinceCueStart = std::max(0LL, effectiveMs - static_cast<long long>(activeCue.delayMs));
                int rampDur = activeCue.pitchRampMs;
                if (rampDur <= 0)
                    rampDur = (activeCue.outPointMs > activeCue.delayMs) ? (activeCue.outPointMs - activeCue.delayMs) : 28000;
                float p = std::clamp(static_cast<float>(sinceCueStart) / static_cast<float>(std::max(1000, rampDur)), 0.0f, 1.0f);
                float eased = p * p * (3.0f - 2.0f * p);
                float curP = std::clamp(activeCue.pitch + (activeCue.endPitch - activeCue.pitch) * eased, 0.65f, 1.25f);
                ma_sound_set_pitch(&g_sound, curP);
                if (g_soundBLoaded) ma_sound_set_pitch(&g_soundB, curP);
            }

            // Smooth VolumeKeyframes automation (breathing swell during silent pauses)
            if (settings.enabled && isActive && cuePlaying && !fadingOut && !lingering && !shouldPause && g_soundLoaded && !activeCue.keyframes.empty())
            {
                auto wallElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                float timePassedSec = 0.0f;
                bool hasTime = SafeRead(g_pTimePassed, timePassedSec) && timePassedSec > 0.01f && timePassedSec < 3600.0f;
                long long effectiveMs = hasTime ? static_cast<long long>(timePassedSec * 1000.0f) : wallElapsedMs;
                if (effectiveMs >= static_cast<long long>(activeCue.delayMs) + activeCue.fadeInMs)
                {
                    float kv = EvalKeyframes(activeCue.keyframes, effectiveMs, activeCue.volume);
                    SetVoiceVol(g_activeVoice, kv * GetEffectiveMasterVolume(settings));
                }
            }

            // Trigger OutPointMs fade-out / outro resolve (only if OutPointMs > delayMs to guard bad INI)
            if (settings.enabled && isActive && cuePlaying && !fadingOut && !g_outroActive && !shouldPause && activeCue.outPointMs > activeCue.delayMs)
            {
                auto wallElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - sceneStart).count();
                float timePassedSec = 0.0f;
                bool hasTime = SafeRead(g_pTimePassed, timePassedSec) && timePassedSec > 0.01f && timePassedSec < 3600.0f;
                long long effectiveMs = hasTime ? static_cast<long long>(timePassedSec * 1000.0f) : wallElapsedMs;
                if (effectiveMs >= activeCue.outPointMs)
                {
                    if (!TryStartOutroResolve(activeCue, settings, now))
                    {
                        FadeOutCurrent(activeCue.fadeOutMs);
                        fadingOut = true;
                        fadeOutEnd = now + std::chrono::milliseconds(activeCue.fadeOutMs + 100);
                        LogLine("OUTPOINT REACHED -> FADE OUT (" + std::to_string(activeCue.fadeOutMs) + "ms)");
                    }
                }
            }

            // Handle event-driven LingerUntil triggers (wanted, exit_interior, enter_vehicle, exit_vehicle, next_cutscene, Wasted)
            if (lingering && !shouldPause)
            {
                auto lingerElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lingerStart).count();
                if (curInterior > 0.45f) lingerSawInterior = true;
                if (inVeh) lingerSawInVeh = true;

                // Debounce exit_interior: require curInterior < 0.15 continuously for 2500ms
                // so brief post-cutscene camera fade-in dips never trigger a false exit
                if (lingerSawInterior && curInterior < 0.15f)
                {
                    if (!interiorExitPending)
                    {
                        interiorExitPending = true;
                        interiorExitSince = now;
                    }
                }
                else
                {
                    interiorExitPending = false;
                }

                bool triggerFired = false;
                std::string triggerReason;
                const std::string& trig = activeCue.lingerUntil;

                if (isWastedOrBusted)
                {
                    triggerFired = true;
                    triggerReason = "WASTED/BUSTED";
                }
                else if (lingerElapsedMs >= 1500 && !trig.empty())
                {
                    if (trig.find("wanted") != std::string::npos && curWanted >= 1)
                    {
                        triggerFired = true;
                        triggerReason = "WANTED (" + std::to_string(curWanted) + "*)";
                    }
                    else if (trig.find("combat") != std::string::npos && isShooting)
                    {
                        triggerFired = true;
                        triggerReason = "COMBAT";
                    }
                    else if (trig.find("exit_interior") != std::string::npos && interiorExitPending &&
                             std::chrono::duration_cast<std::chrono::milliseconds>(now - interiorExitSince).count() >= 2500)
                    {
                        triggerFired = true;
                        triggerReason = "EXIT_INTERIOR";
                    }
                    else if (trig.find("enter_vehicle") != std::string::npos && !lingerSawInVeh && inVeh)
                    {
                        triggerFired = true;
                        triggerReason = "ENTER_VEHICLE";
                    }
                    else if (trig.find("exit_vehicle") != std::string::npos && lingerSawInVeh && !inVeh)
                    {
                        triggerFired = true;
                        triggerReason = "EXIT_VEHICLE";
                    }
                }

                // Universal Spatial Zone Guard: aftermath cues auto-resolve if player leaves the scene area
                bool isDriveCue = (trig.find("exit_vehicle") != std::string::npos);
                float effMaxDist = (activeCue.maxLingerDistance > 1.0f) ? activeCue.maxLingerDistance
                    : (isDriveCue ? 0.0f : settings.defaultMaxLingerDistance);
                if (!triggerFired && effMaxDist > 1.0f && hasLingerOrigin && hasPlayerPos && lingerElapsedMs >= 3000)
                {
                    float dx = playerX - lingerOriginX;
                    float dy = playerY - lingerOriginY;
                    float dist = std::sqrt(dx * dx + dy * dy);
                    if (dist >= effMaxDist)
                    {
                        triggerFired = true;
                        triggerReason = "LEFT_AREA (" + std::to_string(static_cast<int>(dist)) + "m)";
                    }
                }

                if (triggerFired || now >= lingerEnd)
                {
                    lingering = false;
                    interiorExitPending = false;
                    bool isActionTrig = (triggerReason.rfind("WANTED", 0) == 0) || (triggerReason == "COMBAT");
                    if (isActionTrig && !activeCue.escalationTrack.empty())
                    {
                        // Mission-exclusive Heist/Combat Escalation Score (stays in Priority 1 until combat & police clear)
                        CueConfig escCue = activeCue;
                        escCue.trackPath = activeCue.escalationTrack;
                        escCue.trackStartMs = activeCue.escalationStartMs;
                        escCue.volume = (activeCue.escalationVolume > 0.0f) ? activeCue.escalationVolume : activeCue.volume;
                        escCue.pitch = activeCue.escalationPitch;
                        escCue.endPitch = 0.0f;
                        escCue.fadeInMs = activeCue.escalationFadeInMs;
                        escCue.loop = true;
                        escCue.loopStartMs = activeCue.escalationStartMs;
                        escCue.loopEndMs = 0;
                        escCue.loopCrossfadeMs = 3500;
                        escCue.autoLoopSeam = true;
                        escCue.lowPassHz = 0.0f;
                        activeCue = escCue;
                        float effMaster = GetEffectiveMasterVolume(settings);
                        cuePlaying = StartCueTrack(activeCue, effMaster, false);
                        escalated = cuePlaying;
                        escWantedClearing = false;
                        escSawWanted = (curWanted >= 1);
                        escLastCombatTime = now;
                        LogLine("MISSION ESCALATION [" + triggerReason + "] -> " + activeCue.trackPath + " (startMs=" + std::to_string(activeCue.trackStartMs) + ")");
                    }
                    else
                    {
                        bool isWantedTrig = (triggerReason.rfind("WANTED", 0) == 0);
                        bool wantOutro = !isWastedOrBusted && !isWantedTrig;
                        if (wantOutro && TryStartOutroResolve(activeCue, settings, now))
                        {
                            LogLine("LINGER TRIGGER [" + (triggerFired ? triggerReason : std::string("TIMEOUT")) + "] -> TRACK OUTRO");
                        }
                        else
                        {
                            if (isWantedTrig) handoffToWanted = true;
                            g_fadeOutWasWasted = isWastedOrBusted;
                            int outMs = isWastedOrBusted ? 1500 : (isWantedTrig ? 2200 : activeCue.fadeOutMs);
                            FadeOutCurrent(outMs);
                            fadingOut = true;
                            fadeOutEnd = now + std::chrono::milliseconds(outMs + 100);
                            LogLine("LINGER TRIGGER [" + (triggerFired ? triggerReason : std::string("TIMEOUT")) + "] -> RESOLVE FADE (" + std::to_string(outMs) + "ms)");
                        }
                    }
                }
            }

            // Monitor Mission Escalation (tracks BOTH wanted stars AND scripted gunfights with 0 stars!)
            if (escalated && !shouldPause)
            {
                if (curWanted >= 1) escSawWanted = true;
                if (curWanted >= 1 || isShooting) escLastCombatTime = now;

                if (isWastedOrBusted)
                {
                    escalated = false;
                    escWantedClearing = false;
                    g_fadeOutWasWasted = true;
                    FadeOutCurrent(1500);
                    fadingOut = true;
                    fadeOutEnd = now + std::chrono::milliseconds(1600);
                    LogLine("MISSION ESCALATION [WASTED/BUSTED] -> SLOW FADE (1500ms)");
                }
                else if (curWanted == 0)
                {
                    auto quietMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - escLastCombatTime).count();
                    int neededQuietMs = escSawWanted ? 1800 : settings.combatClearDelayMs;
                    if (quietMs >= neededQuietMs)
                    {
                        escalated = false;
                        escWantedClearing = false;
                        if (TryStartOutroResolve(activeCue, settings, now))
                        {
                            LogLine("MISSION ESCALATION [ESCAPED/CLEAR] -> REAL TRACK OUTRO");
                        }
                        else
                        {
                            FadeOutCurrent(4000);
                            fadingOut = true;
                            fadeOutEnd = now + std::chrono::milliseconds(4100);
                            LogLine("MISSION ESCALATION [ESCAPED/CLEAR] -> FADE OUT (4000ms)");
                        }
                    }
                }
            }

            // Monitor Auto-Outro natural completion (with gentle 900ms safety tail at audioEndMs)
            if (g_outroActive && !fadingOut && !shouldPause)
            {
                if (ma_sound* cur = ActiveSound())
                {
                    ma_uint64 cursor = 0;
                    ma_sound_get_cursor_in_pcm_frames(cur, &cursor);
                    ma_uint32 sr = ma_engine_get_sample_rate(&g_engine);
                    int curMs = (sr > 0) ? static_cast<int>((cursor * 1000ULL) / sr) : 0;
                    if (ma_sound_at_end(cur) || (g_outroEndMs > 0 && curMs >= g_outroEndMs))
                    {
                        UnloadSound();
                        cuePlaying = false;
                    }
                    else if (g_outroEndMs > 900 && curMs >= g_outroEndMs - 900)
                    {
                        FadeOutCurrent(900);
                        fadingOut = true;
                        fadeOutEnd = now + std::chrono::milliseconds(950);
                    }
                }
                else
                {
                    UnloadSound();
                    cuePlaying = false;
                }
            }

            // Clean up finished fade-out or naturally ended non-looping track
            if (fadingOut && !shouldPause && now >= fadeOutEnd)
            {
                UnloadSound();
                fadingOut = false;
                handoffToWanted = false;
                cuePlaying = false;
            }
            else if (cuePlaying && !lingering && !fadingOut && !g_outroActive && !shouldPause && g_soundLoaded && !activeCue.loop && ma_sound_at_end(&g_sound))
            {
                UnloadSound();
                handoffToWanted = false;
                cuePlaying = false;
            }

            // Publish CutsceneScoreIV state to shared coordination memory (Priority 1)
            // Release immediately on WANTED handoff so LibertyLiveAudio action music crossfades in seamlessly
            if (auto* cd = g_coord.Data())
            {
                bool holdPriority1 = !handoffToWanted && (isActive || cuePlaying || lingering || fadingOut);
                InterlockedExchange(&cd->cutsceneActive, holdPriority1 ? 1 : 0);
                InterlockedExchange(&cd->cutsceneHeartbeat, static_cast<LONG>(GetTickCount()));
            }

            wasActive = isActive;
            std::this_thread::sleep_for(std::chrono::milliseconds(settings.pollMs));
        }

        UnloadSound();
        UpdateGameMusicEase(std::chrono::steady_clock::now(), true); // restore radio immediately on game exit
        if (g_engineReady)
        {
            ma_engine_uninit(&g_engine);
            g_engineReady = false;
        }
    }
    HMODULE g_hModule = nullptr;
    std::atomic<bool> g_initialized{ false };

    bool IsUltimateASILoaderPresent()
    {
        for (const char* name : { "dinput8.dll", "dsound.dll", "xlive.dll", "vorbisFile.dll", "binkw32.dll" })
        {
            if (HMODULE h = GetModuleHandleA(name))
                if (GetProcAddress(h, "IsUltimateASILoader") != nullptr)
                    return true;
        }
        return false;
    }

    void StartPlugin()
    {
        bool expected = false;
        if (!g_initialized.compare_exchange_strong(expected, true))
            return;

        char path[MAX_PATH]{};
        GetModuleFileNameA(g_hModule, path, MAX_PATH);
        std::string fullPath(path);
        size_t pos = fullPath.find_last_of("\\/");
        g_baseDir = (pos != std::string::npos) ? fullPath.substr(0, pos) : ".";
        g_iniPath = g_baseDir + "\\CutsceneScoreIV.ini";
        g_logPath = g_baseDir + "\\CutsceneScoreIV.log";

        g_coord.Init();
        LogLine("CutsceneScoreIV 3.2 loaded");
        LoadConfig();

        g_running.store(true);
        g_worker = std::thread(WorkerLoop);
    }
}

extern "C" __declspec(dllexport) void InitializeASI()
{
    StartPlugin();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        if (!IsUltimateASILoaderPresent())
            StartPlugin();
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        if (auto* cd = g_coord.Data())
        {
            InterlockedExchange(&cd->cutsceneActive, 0);
            InterlockedExchange(&cd->cutsceneMutedRadio, 0);
        }
        RestoreGameMusicImmediate();
        g_running.store(false);
        if (lpReserved == nullptr && g_worker.joinable())
            g_worker.join();
        else if (g_worker.joinable())
            g_worker.detach();
        RestoreGameMusicImmediate();
        g_coord.Shutdown();
        LogLine("CutsceneScoreIV unloaded");
    }
    return TRUE;
}
