# Limitations

What LiteClip does not do, or cannot do on some systems. Each item names what happens instead.

## Capture
- **Exclusive fullscreen.** Window capture of a game in true exclusive fullscreen (not borderless or "fullscreen optimizations") can deliver black or frozen frames, depending on the game and driver. LiteClip keeps buffering what WGC delivers. Use borderless windowed mode, or desktop mode for such titles.
- **Protected windows.** Windows that exclude themselves from capture (`WDA_EXCLUDEFROMCAPTURE`, some anti-cheat overlays or DRM video) are refused with "This game blocks screen capture". LiteClip never bypasses this.
- **Yellow border on Windows 10.** The capture border can only be hidden on Windows 11 / build 20348 and later (`IsBorderRequired`). Windows 10 also shows a one-time capture consent prompt for some window types.
- **Minimized game.** Capture pauses (a minimized window has no picture), and the paused time is not in the clip. With "Pause when the game is in the background" on, the same applies whenever another window has focus.
- **Game in the background.** By default capture continues. Some games lower their frame rate or stop drawing while unfocused, and the clip shows that.
- **Multi-GPU laptops.** LiteClip captures and encodes on the adapter that owns the display. A game rendering on the discrete GPU while the panel is driven by the integrated GPU is encoded on the integrated GPU's encoder.
- **HDR.** HDR games are captured as SDR (8-bit BGRA, BT.709). Tone mapping is left to Windows.
- **Upscaling.** A source smaller than the chosen resolution is upscaled, with a notice. LiteClip never upscales silently.

## Performance
- **Frame-rate cost above the 5% target.** In a fully GPU-bound synthetic game, LiteClip's window capture costs 7.1–8.0% of the frame rate on the reference machine (BENCHMARKS.md). Most of it comes from Windows compositing a window that is being captured, which LiteClip cannot avoid without hooks. Games that are CPU-bound or frame-capped lose less. Lower the capture frame rate to 30 fps for a small gain.

## Clip length and timing
- A clip starts on the keyframe at or before the requested start, so it can be up to 1 s (one GOP) longer than the chosen duration. Edit lists are not used for this, because Windows' MP4 reader ignores them (see DECISIONS.md, D5).
- The last about 0.3 s before the key press is included. The clip ends where both audio and video have data.

## Audio
- **Per-game audio** (a separate Game track) and per-app tracks need Windows 11, or Windows 10 build 20348 or later. On older builds the game and other apps cannot be told apart: everything that plays is recorded on one "All audio" track, and saved app volumes do not apply.
- Games that play audio from a separate process outside their process tree (rare launcher-hosted audio) land on an app track instead of Game.
- **Per-app tracks.** An app is found when it opens an audio session (at once, by notification) and gets its track on its first sound. A sound in the first few milliseconds after an app opens its session can be missed. Apps are named by their executable's description ("Spotify", "Discord"), so two apps with the same description get "(2)" added. After 8 app tracks in one recording, further apps share an "Other apps" track. Windows system sounds (notification chimes) are not recorded. Audio routers such as Voicemeeter are not recorded as apps, because they replay other apps' sound; the apps routed through them are recorded directly.
- **Saved app volumes** apply to new clips' mix. The editor's starting values use the volumes saved now, matched by track name, so a clip recorded before you changed a volume opens with the new value.
- **Separate tracks in other players.** The source tracks are disabled tracks: Windows' players and most upload sites play only the mix. Some players (VLC, for example) list the others as extra audio tracks you can switch to.
- When an audio device changes (for example a Bluetooth headset switching profiles), the stream is reopened and the gap is filled with silence.
- **Very long replays.** The replay length has no maximum. Long replays need the disk-backed buffer (it reserves its full size on the drive while capturing, about 8 GB per hour at the default 15 Mbps) and keep a packet index in memory (about 15 MB per replay hour at 60 FPS). Saving a long clip takes as long as copying that many gigabytes.

## Detection
- Games outside Steam, Epic, Battle.net, the Xbox app and the built-in list are not detected until you add them with **Games…**. This trades coverage for never recording a non-game by mistake.
- Itch.io, GOG Galaxy, EA app and Ubisoft Connect installs are not recognized by layout (no reliable marker); add their executables manually.
- Browser games are never detected, because browsers are on the deny list.

## Clip editor
- **Exports are re-encoded.** Exporting decodes and re-encodes the video (D21), so it is slower than a file copy (about 0.5 s for 7 s of 720p on the reference machine) and an "Original quality" export has slightly lower quality than the source, at a bitrate 25% above it.
- **Audio ends up to about 45 ms short.** The exported audio can end a few tens of milliseconds before the video, because AAC encodes in 21 ms frames and the encoder's priming delay is not padded at the end.
- **"Small file" is a target, not a guarantee.** It aims for 9.5 MB; very long edits are given low resolution and bitrate to fit, and the preset says so in its size estimate.
- **No effects.** There are no titles, transitions, speed changes, crops or filters; the editor trims, cuts and mixes.
- The editor reads H.264 and AAC in MP4, as LiteClip writes. Other MP4 files open if Media Foundation can decode them, edited as one audio track.

## Saved-clip pop-up
- Games in exclusive fullscreen draw over every window, so the pop-up cannot be seen there (borderless and windowed games show it). The sound still plays.
- The pop-up is excluded from screen capture (Windows 10 2004 or later), so streaming or recording tools such as OBS or Discord screen share do not show it either.
- It appears on the monitor of the window in front (the game), in the top-left corner of that monitor's work area.

## Clip-saved sound
- Only the first 10 seconds of the chosen file are played, and files over 32 MB are refused.
- The sound plays through Windows' default output at LiteClip's volume in the Windows volume mixer; there is no separate volume setting.
- The sound is played when the clip file is complete, so with very long clips it can come a moment after the hotkey.
- On Windows versions without per-process audio capture (before Windows 10 2004), "All audio" recording would include the save sound.

## Privacy behavior that can surprise
- **The microphone records by default** (D20), whether or not you are speaking, into every clip, on its own track. Mute it in the editor before sharing a clip, or turn it off in the settings. Clips also include other apps' sound (voice chat, music, a browser) by default, each on its own track. An app muted in **App volumes** is left out of the mix but is still on its own hidden track in the clip file (so you can unmute it later); mute it in the editor before sharing if the file itself must not contain it.
- **Locking, sleep, the display turning off, UAC prompts and Ctrl+Alt+Del** clear the buffer. Capture starts again from zero afterwards, so a moment just before a UAC prompt cannot be saved.
- Closing the game clears its buffer. Save before you quit.
- "Cleared" means the buffer is released, not securely wiped:
  - In memory mode, the pages are freed when capture stops (after any export in progress finishes reading them). Windows zeroes them before reuse. Like any process memory, they can be written to the page file under memory pressure.
  - In disk-backed mode, the temporary file is deleted, but its contents are not overwritten, so they can remain in free disk space until it is reused. Use memory mode if that matters to you.

## Platform
- **64-bit Windows only.** Windows 10 2004 or later; Windows 11 recommended. ARM64 Windows is not built.
- **N editions** need the Media Feature Pack (Media Foundation). Without it Windows reports a missing DLL (mfplat.dll) and LiteClip does not start.
- **Not code-signed.** Smart App Control on Windows 11 blocks unsigned apps it does not know, with no per-app exception, and SmartScreen or antivirus programs may stop LiteClip or its Setup. See "If Setup or LiteClip does not open" in the README.
- **Software encoding** is opt-in and uses noticeable CPU at 1080p60. The Microsoft H.264 MFT is limited to the profiles and levels it supports.

## Not included by design
- No uploading, cloud, account or overlay. The editor has no effects (see Clip editor).
- No network access of any kind: no updates and no crash reports. Check for new versions manually.

## What was not verified on the reference machine
- Real play sessions of Roblox, Minecraft (Java and Bedrock), Vulkan and OpenGL titles, and exclusive fullscreen games. The automated tests use a synthetic D3D11 game placed in a Steam library layout. See TESTING.md and the final gate report.
- 1-, 4- and 8-hour real-time soaks. Only the 30-minute soak and an 8-hour simulated buffer soak were run.
- AMD and Intel encoders. Only an NVIDIA RTX 4060 Ti was available; the code path is the same Media Foundation interface.
