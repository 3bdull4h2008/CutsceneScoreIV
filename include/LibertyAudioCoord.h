#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Shared inter-mod coordination block between CutsceneScoreIV.asi and LibertyLiveAudio.asi.
// Priority order enforced:
//   1. Cutscene / Mission Score (CutsceneScoreIV, including LingerAfterEndMs)
//   2. Police / Wanted Score    (LibertyLiveAudio)
//   3. Flight / Helicopter      (LibertyLiveAudio)
//   4. Living World Ambience    (LibertyLiveAudio)
struct LibertyAudioCoordData
{
    uint32_t magic;                  // 0x4C414331 ('LAC1')
    uint32_t version;                // 1
    volatile LONG cutsceneActive;    // 1 while CutsceneScoreIV is playing, lingering, or fading out
    volatile LONG cutsceneMutedRadio;// 1 while CutsceneScoreIV owns PREF_MUSIC_VOLUME mute
    volatile LONG liveMutedRadio;    // 1 while LibertyLiveAudio owns PREF_MUSIC_VOLUME mute
    volatile LONG savedGameMusicVol; // Shared real user PREF_MUSIC_VOLUME (0..10, or -1 if uninitialized)
    volatile LONG cutsceneHeartbeat; // GetTickCount() refreshed by CutsceneScoreIV
    volatile LONG liveHeartbeat;     // GetTickCount() refreshed by LibertyLiveAudio
};

class LibertyAudioCoord
{
public:
    static constexpr uint32_t kMagic = 0x4C414331u; // 'LAC1'
    static constexpr uint32_t kVersion = 1u;

    bool Init()
    {
        if (m_data) return true;
        m_map = CreateFileMappingA(
            INVALID_HANDLE_VALUE,
            nullptr,
            PAGE_READWRITE,
            0,
            static_cast<DWORD>(sizeof(LibertyAudioCoordData)),
            "Local\\LibertyAudioCoord_v1");
        if (!m_map) return false;
        bool alreadyExists = (GetLastError() == ERROR_ALREADY_EXISTS);
        m_data = static_cast<LibertyAudioCoordData*>(
            MapViewOfFile(m_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(LibertyAudioCoordData)));
        if (!m_data)
        {
            CloseHandle(m_map);
            m_map = nullptr;
            return false;
        }
        if (!alreadyExists || m_data->magic != kMagic || m_data->version != kVersion)
        {
            m_data->magic = kMagic;
            m_data->version = kVersion;
            InterlockedExchange(&m_data->cutsceneActive, 0);
            InterlockedExchange(&m_data->cutsceneMutedRadio, 0);
            InterlockedExchange(&m_data->liveMutedRadio, 0);
            InterlockedExchange(&m_data->savedGameMusicVol, -1);
            InterlockedExchange(&m_data->cutsceneHeartbeat, 0);
            InterlockedExchange(&m_data->liveHeartbeat, 0);
        }
        return true;
    }

    void Shutdown()
    {
        if (m_data)
        {
            UnmapViewOfFile(m_data);
            m_data = nullptr;
        }
        if (m_map)
        {
            CloseHandle(m_map);
            m_map = nullptr;
        }
    }

    LibertyAudioCoordData* Data() const { return m_data; }

    bool IsCutsceneScoreActive() const
    {
        if (!m_data) return false;
        if (InterlockedCompareExchange(&m_data->cutsceneActive, 0, 0) == 0) return false;
        DWORD hb = static_cast<DWORD>(InterlockedCompareExchange(&m_data->cutsceneHeartbeat, 0, 0));
        return (GetTickCount() - hb) < 5000u;
    }

    bool IsCutsceneMutingRadio() const
    {
        if (!m_data) return false;
        if (InterlockedCompareExchange(&m_data->cutsceneMutedRadio, 0, 0) == 0) return false;
        DWORD hb = static_cast<DWORD>(InterlockedCompareExchange(&m_data->cutsceneHeartbeat, 0, 0));
        return (GetTickCount() - hb) < 5000u;
    }

    bool IsLiveMutingRadio() const
    {
        if (!m_data) return false;
        if (InterlockedCompareExchange(&m_data->liveMutedRadio, 0, 0) == 0) return false;
        DWORD hb = static_cast<DWORD>(InterlockedCompareExchange(&m_data->liveHeartbeat, 0, 0));
        return (GetTickCount() - hb) < 5000u;
    }

    int32_t GetSharedSavedMusicVol() const
    {
        if (!m_data) return -1;
        return static_cast<int32_t>(InterlockedCompareExchange(&m_data->savedGameMusicVol, 0, 0));
    }

    void SetSharedSavedMusicVol(int32_t v)
    {
        if (!m_data) return;
        InterlockedExchange(&m_data->savedGameMusicVol, static_cast<LONG>(v));
    }

private:
    HANDLE m_map = nullptr;
    LibertyAudioCoordData* m_data = nullptr;
};
