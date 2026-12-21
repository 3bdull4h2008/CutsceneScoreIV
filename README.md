# CutsceneScoreIV

ASI plugin for Grand Theft Auto IV: The Complete Edition (1.2.0.59) that plays custom music during cutscenes and mission transitions using `miniaudio`.

Works alongside FusionFix with no ScriptHookDotNet, IV-SDK .NET, or `bass.dll` dependency.

## What it does
- **INI-driven cutscene cues**: Match any cutscene name (supports `*` wildcards) to any `.wav`, `.mp3`, `.flac`, or `.ogg` file with custom `InPointMs`, `OutPointMs`, `TrackStartMs`, `FadeInMs`, `FadeOutMs`, and `VolumeKeyframes`.
- **Event-driven linger (`LingerUntil`)**: Keep music playing after a cutscene ends until an in-game event happens (`wanted`, `next_cutscene`, `exit_interior`, `enter_vehicle`, `exit_vehicle`). Resets cleanly on Wasted/Busted or loading screens.
- **Skip handling (`PlayOnSkip`)**: Cues with a gameplay bridge (`LingerUntil` or `LingerAfterEndMs`) still start cleanly if you skip the cutscene.
- **Pitch & resolution**: Supports gradual `Pitch -> EndPitch` across a cue, warm low-pass dissolve (`ResolveLowPassHz`) on fade-out, and equal-power crossfade looping (`AutoLoopSeam`).
- **Car radio handling**: During post-cutscene linger, sets the car radio to `RADIO_OFF` without locking `PREF_MUSIC_VOLUME`. Tuning a station yields the score; turning the radio off or exiting resumes it.
- **LibertyLiveAudio sync**: Shares priority state via `Local\LibertyAudioCoord_v1`.

## Install
1. Copy `CutsceneScoreIV.asi` and `CutsceneScoreIV.ini` into `GTAIV\plugins\`.
2. Place your audio files in `GTAIV\plugins\CutsceneScore\tracks\` (or update `Track=` paths in the INI).

## Hotkeys
- `F9` - reload `CutsceneScoreIV.ini`
- `F10` - mute/unmute plugin

## Building
Requires Visual Studio 2022 Build Tools (x86). Run `build.bat` to output `build\CutsceneScoreIV.asi`.

## Credits
Created by Abdullah Atef (Proud Jordanian).
Uses [miniaudio](https://github.com/mackron/miniaudio) by David Reid.
