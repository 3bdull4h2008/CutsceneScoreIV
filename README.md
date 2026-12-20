# CutsceneScoreIV (v2.19)

Modern, zero-hook, zero-FPS-impact C++17 `.asi` cutscene & mission score engine for **Grand Theft Auto IV: The Complete Edition (1.2.0.59)** powered by `miniaudio.h`.

## Features
- **100% INI-Driven**: Works on any cutscene (`CutsceneName` with wildcard `*` support) and any audio file (`.wav`, `.mp3`, `.flac`, `.ogg`).
- **Event-Driven Gameplay Bridges (`LingerUntil`)**: `wanted`, `next_cutscene`, `exit_interior`, `enter_vehicle`, `exit_vehicle` — plus automatic `Wasted/Busted` and `Loadscreen` cleanup.
- **Skip-Resilient (`PlayOnSkip = 1`)**: Gameplay-bridging cues still launch smoothly into linger even if the cutscene is skipped.
- **Dynamic Pitch & Cinematic Resolution**: Continuous full-cue `Pitch -> EndPitch` ramping + warm Low-Pass dissolve (`ResolveLowPassHz`) on exit.
- **Equal-Power Crossfade Loop (`AutoLoopSeam`)** + `VolumeKeyframes`.
- **GTA V Native `RADIO_OFF`**: Keeps GTA IV's radio wheel 100% unlocked in vehicles while starting silent for tension; tuning any station smoothly yields the score.
- **Shared Coordination (`Local\LibertyAudioCoord_v1`)**: Priority 1 coordination with `LibertyLiveAudio.asi`.
- **Hotkeys**: `F9` Hot-reload INI | `F10` Live mute/unmute.

## Build (Windows x86, VS 2022 Build Tools)
1. Run `build.bat` -> produces `build\CutsceneScoreIV.asi`.
2. Copy `build\CutsceneScoreIV.asi` and `config\CutsceneScoreIV.ini` into `<GTAIV>\plugins\`.

---

## Credits & Author
- **Author**: **Abdullah Atef (عبدالله عاطف)** — **Proud Jordanian 🇯🇴**
- All rights reserved © Abdullah Atef. Built for the GTA IV PC modding community.

