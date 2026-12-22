# LiteClip

**[Download the latest installer](https://github.com/evanbluewasabi/LiteClip/releases/latest)** (Windows 10 2004 or later, 64-bit). Run `LiteClip-<version>-Setup.exe`; no administrator rights needed. See [Install](#install) for the Windows SmartScreen prompt.

LiteClip is a small native Windows app that keeps the last few seconds or minutes of your game in a replay buffer. Press a hotkey and that moment is saved as an MP4. A built-in clip gallery and editor let you trim clips, cut out parts and mute or rebalance each audio source, down to each app (Spotify, Discord, a browser). LiteClip has no account and no network access.

- **Game mode (default).** LiteClip waits until a game is in front, then captures only that game's window, plus all audio: the game's sound, each other app's sound (voice chat, music, a browser) and your microphone. It keeps recording while you use other windows, because window capture records only the game window, not what covers it. It pauses while the game is minimized, or whenever another window has focus if you turn on "Pause when the game is in the background". It clears the buffer when the game closes.
- **Desktop mode.** Captures a monitor you choose. It never starts by itself: you switch it on each time, and you can pause it.
- **Separate audio tracks, one per app.** Every clip has one mixed audio track that every player plays, plus a hidden track for each source: Game, Microphone, and each app that made a sound (for example Spotify, Discord, Firefox). The editor uses those to mute your microphone or any app, or turn one down or up, in one clip.
- **Saved app volumes.** In **App volumes…** set how loud each app is in new clips, for example Spotify at 50%, Discord at 150% and Firefox muted. Each app is still recorded at full volume on its own track, so the editor can change it again for any clip.
- **Clip gallery and editor.** Browse clips as thumbnails, search them, filter by game and mark favorites. Open one to trim it, split and delete parts, mute or change the volume of each source, and export a new file. The original clip is never changed.
- **Hardware encoding.** H.264 is encoded on the GPU (NVIDIA NVENC, AMD AMF or Intel Quick Sync through Media Foundation). Audio is AAC, 48 kHz stereo (192 kbps mix, 128 kbps for the game and microphone, 96 kbps per app). CPU encoding is used only if you allow it.
- **Bounded memory.** The replay buffer holds compressed video, sized exactly for the chosen duration and quality. If a setting would exceed the memory budget, LiteClip tells you and offers an opt-in disk-backed buffer. It never silently uses more memory.
- **Private by design.** No telemetry and no network access (the build check confirms that no networking library is imported). Capture stops and the buffer is cleared when you lock the PC, when it sleeps, or when a secure desktop (UAC prompt, Ctrl+Alt+Del) appears.

![Clip gallery](docs/screenshots/clip-gallery.png)

![Clip editor with one track per app](docs/screenshots/clip-editor.png)

![Saved-clip pop-up](docs/screenshots/clip-saved-popup.png)

## Requirements

- Windows 10 version 2004 (build 19041) or later, 64-bit. Windows 11 is recommended.
- Separate Game and per-app tracks need Windows 11, or Windows 10 build 20348 or later. On older builds all computer sound is recorded on one "All audio" track.
- A GPU with a hardware H.264 encoder (most GPUs from 2014 onward). Otherwise, enable "Allow the software encoder".
- Media Foundation. It is included in Windows, except "N" editions, which need the Media Feature Pack.

## Install

**Installer (recommended).** Run `LiteClip-1.0.2-Setup.exe`. It installs for the current user into `%LOCALAPPDATA%\Programs\LiteClip` without administrator rights, adds a Start menu shortcut (a desktop shortcut is optional) and an entry in Settings > Apps for uninstalling. Running a newer Setup upgrades in place: it closes a running LiteClip first, and settings are kept. Uninstalling never removes clips; it asks whether to remove LiteClip's settings and logs too.

The installer is not code-signed, so Windows SmartScreen may say "Windows protected your PC" the first time: choose **More info**, then **Run anyway**.

### If Setup or LiteClip does not open

LiteClip is not code-signed, so Windows or an antivirus program can stop it before any of its own code runs. Running it as administrator does not change that.

- **Smart App Control (Windows 11).** Open Windows Security > App & browser control > Smart App Control settings. If it is **On**, it blocks unsigned apps it does not know, and Windows has no way to allow a single app. LiteClip cannot run on that PC while it is on. Whether to turn it off is your decision: it protects the whole PC, not only against LiteClip.
- **SmartScreen.** On "Windows protected your PC", choose **More info**, then **Run anyway**. If nothing appears, right-click the downloaded file, choose **Properties**, tick **Unblock** if it is there, and select OK.
- **Antivirus.** Look in its history or quarantine for LiteClip. In Windows Security this is Virus & threat protection > Protection history.
- **LiteClip is already running.** Click the **^** arrow on the taskbar and look for its round icon. From version 1.0.2, LiteClip tells you if a running copy has stopped responding; earlier versions closed without a message.
- **Installed with another person's administrator password.** Setup installs for the account that runs it, so run it normally instead of as administrator.

Still stuck? [Open an issue](https://github.com/evanbluewasabi/LiteClip/issues) with your Windows version, what you see, and the files in `%LOCALAPPDATA%\LiteClip\logs` if that folder exists. If it does not exist, LiteClip itself never started.

**Portable.**

1. Unzip `LiteClip-1.0.2-win64.zip` anywhere, for example `C:\Tools\LiteClip`.
2. Run `LiteClip.exe`. It needs no installer and no administrator rights.
3. Settings and logs are kept in `%LOCALAPPDATA%\LiteClip`. To remove LiteClip, delete that folder and the program folder. If you turned on "Launch at startup", turn it off first, or delete the `LiteClip` value under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.

## Use

1. Start a game. The status changes from **Waiting for game** to **Game detected**, then **Buffering**, and the tray icon turns green.
2. Press **Ctrl+Shift+F10** (you can change it) or click **Save clip**. The clip is written in the background to `%USERPROFILE%\Videos\Clips` as `GameName_YYYY-MM-DD_HH-MM-SS.mp4`.
3. Click **Clip gallery & editor** (or the tray menu's **Clip gallery and editor**) to see your clips, or **Open clips folder** to open the folder in Explorer. LiteClip never deletes or overwrites a clip unless you delete it in the gallery, which moves it to the Recycle Bin.

**Clip gallery**
- Clips are shown newest first as cards with a thumbnail, length, game and size. Search by name, filter by game, sort by date, length, size or name, and show favorites only (click the star).
- Double-click or press Enter to edit. Right-click for Play, Show in folder, Favorite, Rename (F2), Copy file (Ctrl+C, to paste into a chat or folder) and Delete (Del, to the Recycle Bin).
- **Saved-clip pop-up.** When a clip is saved, a small card slides in at the top left of the game's monitor ("Clip saved · Minecraft — LiteClip saved the last 1 minute 23 seconds of gameplay"), stays about 3.5 seconds and slides back out to the left. It never takes focus or clicks, is not a Windows notification (nothing goes to the notification center), and is hidden from screen capture so it never appears in a clip. Errors while you play use the same pop-up in red.
- **Deleting clips.** Hover a clip and click its bin, select it and press Del, or use the **Delete** button at the bottom. Ctrl+click and Shift+click select several clips (Ctrl+A selects all) and delete them with one confirmation. In the editor, **Delete clip** deletes the open clip. Deleted clips go to the Recycle Bin, so they can be restored.
- New clips appear by themselves.

**Clip editor**
- The timeline shows the video and a waveform for each audio source. Drag the ends of a part to trim it, or use **Trim start** / **Trim end** at the playhead. **Split** cuts the part at the playhead; **Delete part** removes the selected part. Removed time is hatched and skipped in the preview.
- Each source has its own row (Game, Microphone, and one per app, such as Spotify or Discord): untick it to leave it out of the export (for example the microphone), or drag its volume from 0 to 200%. App rows start at your saved app volumes. The preview plays what the export will contain.
- **Export** saves `<name>_edited.mp4` next to the original, at Original quality, 1080p, 720p or as a small file under 10 MB (for chat apps that limit uploads). **Export as…** lets you choose the name and folder. The original clip is kept unchanged.
- Undo and redo cover every edit.

| Key | Action |
|---|---|
| Space or K | Play / pause |
| ← / → | Previous / next frame |
| Shift+← / Shift+→, J / L | Back / forward 1 s, 5 s |
| Home / End | Start / end |
| I / O | Trim start / end at the playhead |
| S | Split at the playhead |
| Delete | Delete the selected part |
| Ctrl+Z / Ctrl+Y | Undo / redo |
| Ctrl+E (or Ctrl+S) | Export; with Shift, Export as… |
| Ctrl+= / Ctrl+− / Ctrl+0 | Zoom the timeline in / out / to fit (Ctrl+wheel also zooms) |
| Esc | Back to the gallery |

| Tray icon | Meaning |
|---|---|
| Gray | Capture disabled, or waiting for a game |
| Yellow | Game detected and starting, paused, or exporting |
| Green | Buffering: a clip can be saved |
| Red | Capture error (the status text says what to do) |

**Games that are recognized automatically**
- Roblox (player only, not Studio)
- Minecraft Java and Bedrock
- Anything installed in a Steam library, the Epic Games Store, Battle.net or the Xbox app
- A built-in list of Riot and other popular games

Launchers, browsers, Discord, Explorer, IDEs and utilities are never treated as games. Use **Games…** to add an executable, or to ignore one.

**Settings**
- Replay length: 15, 30, 45, 60 or 90 seconds; 2, 3, 5 or 10 minutes; or a custom length in minutes and seconds, with no maximum. A length too large for the 1.5 GB memory budget is offered the disk-backed buffer instead, which is limited only by free disk space (2 GB is always left free).
- Resolution: 480p to 4K. Frame rate: 30 or 60 FPS.
- Bitrate: automatic, or 4, 8, 15, 25 or 50 Mbps.
- Audio: game audio, other apps and the microphone are all on by default, each on its own track, with one track per app (any of them can be turned off). The microphone keeps recording even when you are not talking; mute it per clip in the editor, or turn it off in settings. In desktop mode every app is recorded, each on its own track.
- App volumes: how loud each app is in new clips (0 to 200%, or muted). The list shows the apps playing sound now and the ones you saved; **Add app…** picks any program. Changes apply to the recording at once, without restarting it.
- Clips folder and hotkey.
- Save sound: a sound played when a clip is saved (off by default). **Choose...** picks any MP3, WAV, M4A, WMA or FLAC file (up to 10 seconds are played); LiteClip keeps a copy in `%LOCALAPPDATA%\LiteClip\sounds`, so the sound keeps working if the original file is moved. **Play** previews it. LiteClip's own sounds are never recorded into clips.
- Launch at startup (off by default). Closing the window with X or Alt+F4 never quits LiteClip: it keeps running, and recording, in the notification area. Quit with **Exit** in its notification-area icon menu (the ^ arrow on the taskbar), or end it in Task Manager.

## Build

Requirements:
- Visual Studio 2022 or later, or the Build Tools, with the "Desktop development with C++" workload (MSVC x64 and Windows 11 SDK).
- CMake 3.24 or later, and Ninja (both included with Visual Studio).
- Node.js (only for the helper scripts).

```
node scripts/build.mjs release           # configure + build into build/release
node scripts/gates/build-check.mjs        # build and verify: x64, static CRT, no network imports, zero warnings
node scripts/gates/run-test.mjs unit      # unit tests
node scripts/package.mjs                  # portable zip in dist/
node scripts/installer.mjs                # installer in dist/ (needs Inno Setup 6: winget install JRSoftware.InnoSetup)
node scripts/gates/startup-check.mjs      # every start shows a window or a message (hidden desktop)
node scripts/gates/installer-check.mjs    # silent install + uninstall into a temp folder, checked
```

Or, from a "Developer PowerShell for VS": `cmake --preset release` then `cmake --build --preset release`.

## Documentation

- [Architecture](docs/ARCHITECTURE.md): components, threads, data flow and the state machine
- [Design decisions](docs/DECISIONS.md)
- [Limitations](docs/LIMITATIONS.md): what LiteClip does not or cannot do
- [Testing](docs/TESTING.md): the test suites and how to run them
- [Benchmarks](docs/BENCHMARKS.md): measured memory, gameplay impact and soak results
- [Third-party notices](docs/THIRD_PARTY_NOTICES.md)

## License

LiteClip is **source-available, not open source**: you may read the code and download and use the official releases, but not copy, modify or redistribute the code or the program without permission. See [LICENSE](LICENSE).

## Credits

LiteClip is made by [evanbluewasabi](https://github.com/evanbluewasabi). It was built together with **Claude**, Anthropic's AI model, working in Claude Code: Claude wrote most of the code, tests and documentation to evanbluewasabi's design and direction.
