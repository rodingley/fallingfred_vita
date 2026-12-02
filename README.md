# Falling Fred for PS Vita

An unofficial fan port of the Android version of **Falling Fred (1.0.16)** to the PS Vita / PS TV. PS Vita port by rodi.

![Falling Fred's LiveArea on the PS Vita](images/livearea.png)

The port is a loader (an "so-loader"): it runs the game's own Unity engine (`libunity.so` and `libmono.so`, from the player's APK) on the Vita and supplies everything it expects from Android (Java calls, OpenGL ES, sound, files, touch). **This repository contains no game code and no game files** - players use the APK from their own copy of the game.

What is different from the phone version:

- Offline only: online scores, Facebook, Twitter, adverts and purchases are removed. The port only goes online to check for its own updates.
- The characters sold in the phone version unlock by reaching a Hi-Score; a locked character says how far you need to fall.
- The replay screen's Share becomes Export, which saves the replay as a video in the Video app.
- The main menu's More Games corner becomes "Found a bug?", with how to report one.
- The tilt help shows a PS Vita and the left stick instead of a phone.
- The menus work with the buttons as well as touch, as in the Vita's own games.

## Download and install

Get `FallingFred_Vita_v1.0.zip` from the [Releases](../../releases) page. Its `README.txt` has the full step-by-step install guide and the controls. Tested on a PCH-1000 with 3.65. In short:

1. Install `kubridge.skprx` (under `*KERNEL` in your taiHEN `config.txt`) and have `libshacccg.suprx` in `ur0:data/` (the ShaRKBR33D app puts it there).
2. Copy the APK of your own copy of Falling Fred **1.0.16** for Android (`com.dedalord.fallingfred`) to `ux0:data/fallingfred/fallingfred.apk`. The port unpacks what it needs from it the first time it starts.
3. Copy `fallingfred.vpk` to `ux0:data/` on the Vita, then in VitaShell go to `ux0:data/`, highlight the file, press X and choose Yes to install.

### Controls

| Button | Action |
| --- | --- |
| Left stick | Steers Fred in a run; moves the highlight in menus |
| Tilting the PS Vita | Steers Fred in a run, while the left stick isn't pushed |
| D-pad | Moves the highlight between a menu's buttons; left and right move a slider |
| X | Presses the highlighted button (O on a Vita set to O for OK) |
| O | Back; carries on a paused run (X on a Vita set to O for OK) |
| START | Pauses and carries on a run; on a menu, its Play |
| L / R | The previous or next character on the character screen |
| Triangle | Deletes the highlighted replay (the game asks first) |
| Touch screen | Plays like the phone version |

The PS button pauses a run. While a replay is being exported, the PS button waits until the video is saved, as in the Vita's own games while they save; PS + START screenshots still work.

### Optional extras

The port also uses these files when they are in place. They are not part of this repository.

| File | Where it goes | What it adds |
| --- | --- | --- |
| `hd.pak` | `ux0:data/fallingfred/` | HD textures |
| `TROPHY.TRP` | `ux0:app/FRED00001/sce_sys/trophy/FRED00001_00/` | PS Vita trophies for the game's achievements; needs Rinnegatamante's [NoTrpDrm](https://github.com/Rinnegatamante/NoTrpDrm) under `*main` in `config.txt` |
| Manual pages (`001.png`, `002.png`, ...) | Inside `fallingfred.vpk`, in `sce_sys/manual/`, before installing it | The LiveArea's manual |

### Updates

When the game starts and the Vita is on Wi-Fi, it checks this repository for a newer release. If there is one, a Vita pop-up asks whether to install it (never during a run); the game then downloads it, installs it and restarts. Saves are kept. Without Wi-Fi nothing happens.

A running app cannot install a new version of itself, so the install is done by a tiny second app, "Falling Fred Updater" (`FFUPDATER`, shipped inside the VPK), the same way VitaShell updates itself: the game installs it and starts it, it installs the update with the Vita's package installer and starts the game again, and the game removes it.

### Saves and the log

Progress is saved in `ux0:data/fallingfred/files/`. The port writes what it is doing to `ux0:data/fallingfred/log.txt`; please include it when you report a bug.

## Building from source

You need [VitaSDK](https://vitasdk.org) with these packages installed through `vdpm`: `taihen`, `kubridge`, `vitaGL`, `vitaShaRK`, `SceShaccCgExt`, `libmathneon`.

```
export VITASDK=$HOME/vitasdk
export PATH=$VITASDK/bin:$PATH
mkdir build && cd build
cmake ..
make
```

The result is `build/fallingfred.vpk`.

With the Vita's IP set once (`cmake -DVITA_IP=<the IP VitaShell shows> ..`, with VitaShell's FTP on), `make send` puts a new build on the Vita and `make log` brings the log and any new screenshots back into `build/`.

Options: `-DCRASH_HANDLER=OFF` leaves out the crash log (the CPU state written to `log.txt` on a crash).

### Publishing a new version

1. Raise `PORT_VERSION` in `src/config.h` and `VITA_VERSION` in `CMakeLists.txt` (`"1.1"` and `"01.10"`, ...), and update the start-up screen's credit (`game_art/credit.png` and `game_art/credit.txt`).
2. Build, then copy `build/fallingfred.vpk` to `release/fallingfred.vpk`.
3. Commit, tag it (`v1.1`, ...) and publish a GitHub release with that tag and the release zip.

The auto-updater reads the latest release's tag and downloads `release/fallingfred.vpk` at that tag through api.github.com (the Vita cannot make secure connections to GitHub's release file servers).

## How it works

| File | What it does |
| --- | --- |
| `src/main.c`, `src/platform_vita.c` | Start-up, the check for kubridge, and the log |
| `src/so_util.c`, `src/stage1.c` | Load, relocate and link `libmono.so` and `libunity.so` |
| `src/apk.c`, `src/apkzip.c`, `src/apkcache.c` | The game's files read straight from the APK, with a shared cache |
| `src/imports.c`, `src/posix.c` | Android/libc functions Mono and Unity need |
| `src/jni.c` | A fake Java VM: answers every Java call the game makes |
| `src/unity.c` | Runs Unity the way its Android side does: the frame loop, touch, buttons, the stick and tilt |
| `src/gfx_vita.c`, `src/gl_real.c` | The screen through vitaGL |
| `src/opensl_vita.c` | Sound (OpenSL ES for FMOD) |
| `src/prefs.c` | The game's saved progress (Unity's PlayerPrefs) |
| `src/mods.c` | Changes to the game while it runs, through Mono (online and paid features hidden, menu buttons, Hi-Score unlocks, Export, "Found a bug?", the tilt help) |
| `src/export.c` | Export: records a replay into an MP4 for the Video app with the Vita's own recorder |
| `src/overlay.c`, `src/png_load.c` | The port's credit on the game's start-up screen |
| `src/hd.c` | HD textures from `hd.pak`, when it is there |
| `src/trophies.c` | The game's achievements as PS Vita trophies, when the trophy pack is there |
| `src/updater.c`, `src/update_util.c`, `src/update_certs.h` | The auto-updater: checks GitHub, asks, downloads and prepares a new version |
| `src/updater_helper.c`, `src/update_promoter.h` | The "Falling Fred Updater" app that installs it and starts the game again |
| `src/crash.c` | The crash log |

## Legal notice

This is an unofficial, non-commercial fan project. It is not made, endorsed, sponsored or approved by Dedalord or by Sony Interactive Entertainment, and is not affiliated with them in any way.

"Falling Fred" and all related names, characters, artwork, music and other content are the property of Dedalord. "PlayStation" and "PS Vita" are trademarks of Sony Interactive Entertainment. All trademarks belong to their respective owners and are used only to describe what this software works with.

No game code or game files are included in this repository. To use the port you must supply the game's APK yourself, from a copy of the game you are legally entitled to use. Do not open issues asking for game files, and do not share them.

The software is free and must not be sold. It is provided "as is", without warranty of any kind; use it at your own risk.

If you are a rights holder and have a concern about this project, please open an issue or contact the author and it will be dealt with promptly, including removal if you ask.

## Credits and licences

- PS Vita port: rodi - Instagram `@rodingley`, Discord `rodingley`
- Falling Fred (c) Dedalord. All rights reserved.
- so-loader code adapted from [gtasa_vita](https://github.com/TheOfficialFloW/gtasa_vita) by Andy Nguyen (MIT licence, see `LICENSE-so_util-AndyNguyen`)
- [vitaGL](https://github.com/Rinnegatamante/vitaGL) and [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante (GNU LGPL v3), linked into the port
- zlib by Jean-loup Gailly and Mark Adler (`src/zlib/LICENSE`)
- kubridge (plugin, installed separately)
- [NoTrpDrm](https://github.com/Rinnegatamante/NoTrpDrm) by Rinnegatamante (plugin, installed separately, for trophies)

The port's own code is released under the MIT licence (`LICENSE`).
