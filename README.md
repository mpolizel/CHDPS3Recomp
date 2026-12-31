# Castlevania: Harmony of Despair PS3 Recomp

A native Windows recompilation of **Castlevania: Harmony of Despair** (PSN, USA,
**NPUB30505**), built on [ps3recomp](https://github.com/sp00nznet/ps3recomp).

<a href="https://recomplauncher.com/game/chdps3recomp"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Castlevania: Harmony of Despair is a multiplayer-focused platform-adventure game in the Castlevania series, featuring an ensemble cast of characters from the 2-D Metroidvania era of games, developed and published by Konami for Xbox 360 in August 2010, and for PlayStation 3 in 2011.

_Description from [Wikipedia](https://en.wikipedia.org/wiki/Castlevania:_Harmony_of_Despair), CC BY-SA 4.0._

> **You must legally own a copy of the game.** No game files, licences or keys
> are distributed with this project, in the repository or in any release. The
> game is translated and built on your PC, from your own copy.

## ☕ Keep the ports coming

<p align="center">
  <a href="https://buymeacoffee.com/mpolizel"><img src="https://img.shields.io/badge/Buy%20me%20a%20coffee-support%20more%20ports-FFDD00?style=for-the-badge&logo=buymeacoffee&logoColor=black" alt="Buy me a coffee"></a>
</p>

**This project is free and always will be.** Every port in this series,
Harmony of Despair included, is built with many hours of AI-assisted reverse engineering,
and that AI time is paid. If you enjoy playing it, a coffee at
**[buymeacoffee.com/mpolizel](https://buymeacoffee.com/mpolizel)** keeps the AI running so **more
games can be ported to native Recomp**. Any amount helps, and thank you!

> [!IMPORTANT]
> **Windows only.** This version runs on Windows 10 and 11 (64-bit). There are no Linux or macOS builds.

> [!IMPORTANT]
> **For the full game you need two files of your own: the game and its licence.**
> - **The game:** the PSN package `UP0101-NPUB30505_00-CASTHARMONYOFDES.pkg`.
> - **The licence (key):** `UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap`, from the purchase of the full version.
>
> With the package alone you get only the trial. No game files or keys are included here.

## Minimum requirements

| | |
|---|---|
| System | Windows 10 or 11, 64-bit |
| Processor | 64-bit (x86-64) with SSE4.1 |
| Graphics | DirectX 12 capable GPU (feature level 11_0) |
| Memory | 8 GB RAM |
| Disk | about 6 GB free during installation |
| Internet | during installation: the PS3 firmware (from Sony) and the build tools, about 500 MB |

Installation takes about 15 to 30 minutes, depending on the PC. It happens once.

## Download (Windows setup pack)

1. Download `CHDPS3Recomp-v<version>-windows-x64.zip` from the [Releases page](https://github.com/mpolizel/CHDPS3Recomp/releases/latest) and unzip it to a folder of your choice.
2. Open **`CHDLauncher.exe`**.

Nothing else needs to be installed: the package carries its own Python, and the installer downloads its build tools.

In the launcher, under **Installation**, choose your game package, then **Install**. For the full game, add your `.rap` under **Licences**. When it's done, **Game → Play** starts it.

The launcher's menu is inspired by the PS3's, with its own art. It runs with keyboard, controller (XInput) or mouse: every screen can be clicked, a click on the key hints at the bottom does what the key does, and the right mouse button is Back. It shows the installation's progress, and comes back when the game closes. Once the game is installed, **Play** shows the game's own icon, and while it is selected the game's background fills the screen and, a moment later, the game's title music plays, as the PS3 plays a game's SND0. The music is the game's own track (`USRDIR/data/sound/bgm_001/title_dhd.msf`, ATRAC3), decoded from your installed copy with ps3recomp's ATRAC3 decoder (FFmpeg's, LGPL-2.1, in `ext/ps3recomp/third_party/at3_standalone`); it loops seamlessly, follows the Volume setting, fades out when you move off Play or the launcher loses the focus, and **Settings > Sound > Menu music** turns it off. Both are read from your installed copy (`game/base/C00` with the full licence, `game/base` for the trial); to use other pictures, put `art/cover.png` (320 x 176) and `art/background.png` (1920 x 1080) in the install folder. **Settings > Color scheme** changes the menu's colours, or lets them change each month like the PS3's. **System > About** says who makes the port, links to its source code and to [buymeacoffee.com/mpolizel](https://buymeacoffee.com/mpolizel), and thanks the projects it builds on. The source is [launcher/launcher.cpp](launcher/launcher.cpp). `build_launcher.bat` builds it with the portable toolchain; the release ships it built, since it holds no game code.

### DLC

In the launcher, choose **Licences > Add DLC** and pick the DLC's zip. The zip holds the DLC's `.pkg` and its `.rap` licence. A `.pkg` with its `.rap` beside it works too.

Most of each DLC is already in the base package. The installer adds what the DLC brings on top:
- its `key.edat`;
- for the stages, the stage's data and music.

It also saves the key derived from the `.rap` beside the DLC's EDATs, and keeps the DLC in `dlc/` so a reinstall puts it back. A DLC with new game code would be translated and built like the game's own.

From the command line:

```powershell
install.bat --dlc=<dlc.zip>
```

As on a PS3, a DLC is offered only with its licence: the game asks `sceNpDrmIsAvailable` about each DLC's EDAT, and [src/port_licence.c](src/port_licence.c) answers OK when `licenses/<content id>.rap` is there. Julius, Yoko and the Pyramid stage are part of the base game in version 1.01, so they need nothing. A PSN avatar or theme package is refused: it has no game files.

You can also install through [RecompLauncher](https://recomplauncher.com): pick the package and, for the full game, the `.rap`. It runs the installer with no console window ([recomplauncher.json](recomplauncher.json)).

From a copy of this repository, run:

```powershell
install.bat <UP0101-NPUB30505_00-CASTHARMONYOFDES.pkg> [UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap]
```

Once it's done, open `build-mingw\CHDPS3Recomp.exe` to play. It needs no arguments and opens no console; its log goes to `out\run.log`. The log of the run before is kept as `out\run-previous.log`, and a crash ends the log with a `[crash]` report. If the game crashed and you opened it again, send `run-previous.log`.

## Updates

When the launcher opens it asks GitHub, in the background, whether there is a newer release. If there is, a notification slides in at the top right, as on the PS3, and a dot stays on **System** (no internet: nothing is shown). **Settings > Interface > Check for updates at start** turns the check off.

**System > Check for updates** then shows **What's new**: the release notes of every version since yours, newest first, wrapped to the screen and scrolled with ↑ ↓ (the notes' install instructions are left out). Choose:
- **Update now**: the update below.
- **Later**: nothing changes; the notification comes back the next time the launcher opens.
- **Skip this version**: no more notifications for that version (`launcher.ini`, `[Update] Skip`); the next one is announced as usual, and **Check for updates** still offers the skipped one.

`CHD_UPDATE_TEST_JSON=<file>` makes the launcher read a release list (GitHub's `/releases` JSON) from that file instead of GitHub, to test the notification and What's new.

The update runs in these steps:
1. It downloads the release.
2. It copies your saves to `save-backups\<date>_before_<version>\`. Those copies are never deleted.
3. It lays the new files over the install.
4. It runs the installer once. The installer deletes the package files that the new version no longer has, then rebuilds only what changed (a few minutes).
5. It reopens the launcher.

The installer only deletes files in the folders that come from the package (`src\`, `tools\`, `cmake\`, `ext\`, `python\`), and only ones missing from the package's own list, `release_files.txt`.

These are never written:
- `gamedata\`: your saves and trophies. The save is `gamedata\dev_hdd0\home\00000001\savedata\NPUB30505__CASTLEVANIA-HOD-SAVE`, the same name a PS3 gives it. Versions up to 0.0.5 named it `BLES00000__…`, and the game renames that folder when it starts;
- `licenses\`, `dlc\`;
- `game\`: the extracted and translated game;
- `build-mingw\`: the built game, which is only rebuilt;
- `cache\`, `out\`;
- `config.ini`, `launcher.ini`.

None of your files are deleted. If the saves changed during the copy anyway, the backup is put back. Checked on an install with saves, settings, the full licence and a DLC, updated from 0.0.2 to 0.0.3: every one of those files came through byte-identical, and the game loaded its save.

Unzipping a new release over the folder by hand and choosing **Installation > Verify installation** does the same.

## Achievements

Started from [RecompLauncher](https://recomplauncher.com), the game's own 12 trophies count as [Recomp Achievements](https://github.com/elripalda/RecompAchievements): unlocks, Beaten/Mastered, rarity and leaderboards on your RecompLauncher profile.

[src/port_achievements.c](src/port_achievements.c) does the following:
- passes each trophy unlock (`sceNpTrophyUnlockTrophy`) on as a native achievement;
- sends the trophy list from your own `TROPHY.TRP`;
- sends the trophies you already had, which the launcher keeps as Casual;
- reports save loads.

Started any other way, it does nothing.

The SDK is the `ext/rl-achievements` submodule, free for games under the Recomp Achievements License.

For development:
- `tools/fake_rl_launcher.py build-mingw\CHDPS3Recomp.exe` plays the launcher's side of the pipe and prints what the game sends;
- `trophy <id>` in the `CHD_DEBUG` console unlocks a trophy through the game's own path.

## Building a release

```powershell
build_launcher.bat                        # CHDLauncher.exe (needs cache\toolchain: run the installer once)
.venv\Scripts\python tools\make_release.py  # dist\CHDPS3Recomp-v<version>-windows-x64.zip
```

`make_release.py` packages the following:
- the launcher and a portable Python (`tools/bundle_python.py`);
- the port's sources, the installer, and ps3recomp's tracked files with `patches/ps3recomp` applied (marked `.chd-patched`, so no Git is needed);
- the docs, licences and manifests.

It checks that `ext/ps3recomp` matches the patch exactly. Before zipping, it refuses to package any game file, key file or the game's klicensee, which it reads from the local EBOOT. Bump `version.txt` first (0.0.1 … 0.0.9, then 0.1.0).

Windows Defender's machine-learning check may flag an unsigned `CHDLauncher.exe` as a false positive. Signing the exe, or reporting it at https://www.microsoft.com/wdsi/filesubmission, avoids that for players.

## Settings

Open them in the launcher under **Settings** (grouped as on the PS3 into **Display**, **Sound**, **Interface**, **Game** and **Controls**, each setting with its current value beside it), or press **F1** in the game to open them over it, with **Back to game** at the top. They are saved in `config.ini` in the game's folder.

| Setting | Choices | Takes effect |
|---|---|---|
| Screen | Windowed, Fullscreen (borderless) | right away; **F11** or **Alt+Enter** in the game too |
| Fullscreen picture | Keep the game's shape (black bars on ultrawide or 16:10), Stretch | right away |
| Window size | 1280x720, 1600x900, 1920x1080, 2560x1440 | right away |
| Volume | 0 to 100% | right away (the game's session in Windows' mixer) |
| Menu music | On, Off | right away (the launcher's music on Play, see above) |
| Resolution | 3840x2160 (4K, sharp), 2560x1440, 1920x1080 (default), 1280x720 | next start |
| VSync | On, Off | next start |
| Show FPS | Off, On (in the title) | right away |
| Esc closes the game | No, Yes | right away |
| Fool's Tablet | Original, Ordinary poison (3 HP a second, as on the Xbox 360, instead of the whole bar in two seconds; offline only) | next start |
| Simon's fireball | Original (it takes his MP and nothing comes out), Works (offline only; Simon's DLC is needed to play as him) | next start |
| Maria's MP recovery | Original (1 MP a second), 2 MP a second (like Shanoa, Charlotte and Yoko, and as players report for the Xbox 360; offline only; Maria's DLC is needed to play as her) | next start |
| Controls | Each player's device; the keyboard's keys and each controller's buttons | next start |

While the settings are open over the game, the controller doesn't reach the game.

**Resolution 3840x2160**: the game draws 1920x1080, so on a 4K screen each of its pixels becomes an exact 2x2 block, drawn sharp (nearest pixel) instead of blurred. Any other size that is a whole multiple is drawn sharp too; the rest, such as 2560x1440, is scaled smoothly.

### Local co-op

**Local Play** takes up to 4 players on one PC: each controller is one player, and a player joins with Start. The game reads controllers through [SDL2](https://www.libsdl.org/) (zlib licence; the installer downloads it with the compiler), so Xbox, DualShock 4, DualSense, Switch Pro and most generic controllers work without Steam Input or DS4Windows. By default (**Automatic**) each controller is one player in the order Windows lists them, and the keyboard plays only while no controller is connected.

**Settings > Controls** fixes who is who: for each of the 4 players, pick **Automatic**, the **Keyboard**, a particular connected controller (two of the same model show as (1) and (2)) or **Nobody**. On the same screen, **Keyboard keys** and each connected controller's **buttons** are remapped on a drawing of the PS3 pad: pick a PS3 button, then press the key or the controller button you want for it (if another PS3 button had it, the two swap). A controller's buttons are kept per model, so every controller of that model uses them. The defaults are the layout below and the controller's own buttons by position. Changes apply the next time the game starts. They are stored in `config.ini` (`[Controls] Player1`..`Player4`, `[Keyboard]`, `[Pad <id>]`).

### Online play

**Online** in the launcher plays the game's Online Play (Co-op and Survival, up to 6 players) without PSN, in two ways: **RPCN**, a public server where anyone can meet, and **Direct connection**, where one player hosts.

#### RPCN

[RPCN](https://github.com/RipleyTom/rpcn) is the free PSN stand-in made for the RPCS3 emulator. In **Online > RPCN > Account**, **Create a new account** (a name, a password and your email; RPCN emails a token, which the launcher asks for at the first login) or **Log in** with an account you already have, from RPCS3 for example. Then **Online > RPCN > Play online** starts the game logged in, and in the game's Online Play one player chooses **Create a Team** and the others **Quick Match** or pick it from the list. No hosting, no addresses and, in most homes, no router changes: the server only puts players together, and the PCs then open the way to each other (UDP 3658). If players can't connect, allow the game in **Online > RPCN > Windows Firewall**; behind CGNAT use Direct connection over a VPN.

- The RPCN name is the player's name in the game.
- Rooms are kept under a communication ID of their own (`NPWR01823_99`), so players of this port and players on RPCS3 don't see each other's teams.
- The password and the token are stored in `launcher.ini` (`[RPCN]`), encrypted with Windows DPAPI: only your Windows account can read them. **Forget this account** removes them.
- **Online > RPCN > Server** changes the server (default `np.rpcs3.net`), for a private RPCN server, for example.

For the game itself the launcher sets `PS3_NET_ONLINE=1`, `RPCN_SERVER=host[:port]` (port 31313 by default), `RPCN_USER`, `RPCN_PASSWORD` and, when there is one, `RPCN_TOKEN`; the game removes the password from its environment once read. The client is `libs/network/rpcn/` in the ps3recomp patch: it speaks RPCN's protocol (TLS through SChannel, protobuf bodies) and turns the matchmaking requests ps3recomp's sceNpMatching2 already sends to psnr into RPCN commands, so the game doesn't know which server it is on. RPCN has no relay and no scoreboards.

#### Direct connection

One player chooses **Online > Direct connection > Host a game**: the launcher runs a small matchmaking server ([psnr](https://github.com/sp00nznet/psnr), in `online\`), shows the address to give friends, asks Windows Firewall to let the server and the game in, and asks the router to forward the ports (UPnP). The others choose **Join a friend** and type only the host's IP address. In the game the host picks Co-op Mode or Survival Mode and **Create a Team**; the others pick the same mode and **Quick Match**. Then **Finalize Team**, everyone chooses **Ready**, and the host chooses **Start the Game**.

If the router doesn't do UPnP, the host forwards TCP and UDP 36100 and UDP 3658 to their PC. Behind CGNAT, use a VPN such as Tailscale or ZeroTier and give friends the VPN address. Every player needs the same version and a different name (**Online > Direct connection > Your online name**). **Online > Direct connection > How it works** has the details.

### Mods

Mods that replace the game's files (textures, text, fonts, music) go in the `mods` folder, each in a folder of its own:

```
mods\My mod\USRDIR\data\menu\book00.dds
```

A mod made for the PS3 release works as it is: unzip it into a folder there and start the game. Nothing is copied over the game's own files: to take a mod out, delete its folder, or put `_` in front of its name to turn it off. If two mods have the same file, the one whose folder name comes last is used. `out\run.log` lists the mods found and the files used, in the lines with `[mods]`.

Mods that change the game's code (`EBOOT.BIN`, `.sprx`) don't work, because the code is translated to a PC program during the install; those files are left out, as are licence files. Mods for the Xbox 360 version (`.hodmod`) don't work either. For online play, use the same mods on every PC.

### Importing a save

**Game > Import a save** continues from a save made in RPCS3. Pick RPCS3's folder (the one with `rpcs3.exe`) or the save's own folder, whose name ends in `__CASTLEVANIA-HOD-SAVE`. The launcher finds it, copies your current save to `save-backups\<date>_before_import` first, and replaces it. A save from another release of the game gets this one's title id. A save copied straight from a PS3 is encrypted and is refused: decrypt it on the PS3 first (Apollo Save Tool can), then import that copy.

**Resolution** (next start): 1920x1080, the default and the game's own (it renders internally at that size), or 1280x720, lighter. At 1080p the backend used to take the game's 1920x1080 surfaces and title art for "the frame so far" because they matched the display, and drew them black; the port turns that guess off (`SCREEN_AS_TEX=0`) and the runtime patch no longer applies it to the game's own render targets.

The installer ([tools/install.py](tools/install.py)) does the rest:
1. Checks the package.
2. Extracts the package.
3. Decrypts the EBOOT and the 118 modules ([tools/ps3crypt.py](tools/ps3crypt.py); no RPCS3 needed).
4. Downloads the PS3 firmware from Sony's servers and keeps only its ATRAC decoder.
5. Translates the game to C++ and builds it.

If it stops, run it again and it picks up where it left off. Nothing opens a console window: every tool runs hidden, and the progress goes to `out\install.log`.

From this repository the installer needs Git and Python 3. A release package carries a portable Python in `python/` ([tools/bundle_python.py](tools/bundle_python.py): python.org's embeddable build plus the tools' packages), and RecompLauncher runs the installer on its `pythonw.exe`. Visual Studio is not needed.

The installer downloads a portable toolchain into `cache/toolchain`, pinned and checked by SHA-256: [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), CMake and Ninja. It builds into `build-mingw/`. libc++ is linked statically, so the exe needs only DLLs that ship with Windows 10/11 (no Visual C++ Redistributable).

A full install takes about 20 minutes. `build.bat` (Visual Studio clang-cl, into `build/`) remains for development.

No keys are in the repository. `ps3crypt.py` reads them from RPCS3's public `key_vault.cpp`/`.h`, downloaded at install time. The game's own klicensee is read from the player's EBOOT.

The `.rap` is copied to `licenses/`. Without it the game runs as the trial, as on a PS3 without the purchase: Alucard only, single player. A small **Trial Mode** label stays in the corner of the window. Adding the `.rap` later (launcher: **Licences > Add licence**) unlocks the full game the next time it starts, with no reinstall.

The manual steps below are what the installer automates.

## Original files (not in the repo)

| File | Content ID | Purpose |
|---|---|---|
| base PKG (~809 MB) | `UP0101-NPUB30505_00-CASTHARMONYOFDES` | trial game (EBOOT + data) |
| unlock PKG (6 KB) | `UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ` | unlock entitlement (`.edat`) |
| `UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap` | same as above | license for the unlock |

## Layout

```
ext/ps3recomp/        toolchain + runtime (git submodule)
game/base/            base PKG extracted (gitignored)
game/unlock/          unlock PKG extracted (gitignored)
game/decrypted/       EBOOT.ELF + .prx decrypted with RPCS3 (gitignored)
out/                  ppu_loader output (gitignored)
recompiled/           lifted C++ (gitignored)
```

## Setup

```powershell
git submodule update --init
py -3 -m venv .venv
.venv\Scripts\python -m pip install -r ext\ps3recomp\requirements.txt
```

## 1. Extract the PKGs (in-tree, no RPCS3)

```powershell
.venv\Scripts\python -I ext\ps3recomp\tools\pkg_extract.py <base.pkg> game\base
.venv\Scripts\python -I ext\ps3recomp\tools\pkg_extract.py <unlock.pkg> game\unlock
```

## 2. Decrypt the binaries (RPCS3)

All binaries are NPDRM SELFs (key rev 0x0A) with a **free license (type 3)**, so the `.rap` is not needed to decrypt. ps3recomp ships no keys, so this uses RPCS3 headless (`rpcs3.exe --decrypt`), unpacked into `tools/rpcs3/` (gitignored, official build from `RPCS3/rpcs3-binaries-win`).

- **EBOOT.BIN** decrypts with the default free klicensee.
- **The 118 `.sprx`** use the game's own klicensee, a 16-byte constant at `EBOOT.elf+0xb67dd4`. Recover it from your own EBOOT with [tools/find_klic.py](tools/find_klic.py), which tries every offset of the ELF against the encrypted SPRX metadata. The script reads the NPDRM keys from RPCS3's `rpcs3/Crypto/key_vault.cpp` and `key_vault.h`. RPCS3 reads the klic from stdin when the first attempt fails.

```bash
# copy the encrypted files to game/decrypted/USRDIR first; output is written next to the input
tools/rpcs3/rpcs3.exe --decrypt game\decrypted\USRDIR\EBOOT.BIN                    # -> EBOOT.elf
python tools/find_klic.py game\decrypted\USRDIR\EBOOT.elf <x.sprx> key_vault.cpp key_vault.h
printf '<KLIC>\n' | tools/rpcs3/rpcs3.exe --decrypt <x.sprx>  # -> x.prx
```

The `.rap` (unlock `CVHDZDLCZUNLOCKZ`) only matters at runtime, when the game checks whether the full version is owned.

## 3. Pipeline

```powershell
.venv\Scripts\python ext\ps3recomp\tools\ppu_loader.py game\decrypted\USRDIR\EBOOT.elf -o out\
.venv\Scripts\python ext\ps3recomp\tools\ppu_lifter.py game\decrypted\USRDIR\EBOOT.elf --functions out\EBOOT.functions.json --hle-stubs out\EBOOT.imports.json --code-end 0x9ced28 --chunks 32 -o recompiled\
.venv\Scripts\python ext\ps3recomp\tools\gen_hle_nids.py --all --out recompiled\ppu_hle_nids.cpp
```

`--code-end 0x9ced28` is the end of the executable sections (the section names are stripped).

Current result: 22,711 functions lifted into 33 chunks (~2.9M lines), 501 jump tables, 266 imports. 73 imports have no HLE handler in ps3recomp yet: sysPrxForUser 18, cellRudp 16, sceNp 13, sys_net 5, sceNp2 5, cellSysutilAvc2 4, sys_io 3, cellResc 3, cellSysutil 2, cellGcmSys 2, sys_fs 1, sceNpCommerce2 1.

Build needs **clang-cl** (VS Installer → "C++ Clang tools for Windows") plus CMake and Ninja.

## 4. Lift the game's PRX modules

The game loads its characters, enemies and shots as 118 PRX modules at run time. Each one is relocated at its own fixed guest base (0x40000000-0x42990000) and lifted with its own symbol prefix:

```powershell
.venv\Scripts\python tools\build_prx.py --jobs 16   # -> game\prx\*.bin, recompiled_prx\*.cpp + prx_table.c
```

At run time [src/port_prx.c](src/port_prx.c) answers `sys_prx_load_module` by copying the module image to its base and registering its functions, calls `module_start` for `sys_prx_start_module`, and implements the `sys_libc` functions the modules call.

## 5. Lift the audio SPU program

All sound goes through Multistream, whose mixer is an SPU program embedded in the EBOOT (69,140 bytes at file offset 0xAF4480). Extract it and lift it to C:

```powershell
.venv\Scripts\python ext\ps3recomp\tools\extract_spu_images.py game\decrypted\USRDIR\EBOOT.elf --output spu_images
.venv\Scripts\python ext\ps3recomp\tools\build_spu_workloads.py --images spu_images --lifted spu --out spu\spu_workloads.c --constructor
```

`spu_images/` and `spu/` come from the game and are not in the repo. CMake picks up `spu/*/spu_recomp.c` and `spu/spu_workloads.c`.

### PS3 firmware (music)

The music is ATRAC3. Multistream decodes it with the firmware's `flashATRAC.pic`, which it reads from `/dev_flash` and loads into the SPU at run time. Sony distributes the firmware for free:

1. Download `PS3UPDAT.PUP` from https://www.playstation.com/en-us/support/hardware/ps3/system-software/.
2. In RPCS3 (`tools\rpcs3\rpcs3.exe`), choose **File → Install Firmware** and select the file.

At startup the port looks for `dev_flash` in `tools/rpcs3/`, `rpcs3/` or on its own, next to the executable, one level above it, and under the working directory. `PS3_DEV_FLASH=<dir>` overrides the search. The decoder runs in the SPU interpreter (`SPU_INTERP_UNLIFTED=1`, on by default). No lift exists for code loaded at run time.

Without the firmware, the SPU stops at the first music stream and there is no sound at all. `SPU_NULL_CALL_RETURN=1` keeps the sound effects alive (the music streams then buzz).

## 6. Build and run

The first build takes about 45 minutes (the EBOOT plus 118 modules, ~850 MB of generated C++).

```powershell
build.bat          # applies patches\ps3recomp\*.patch to the submodule, then CMake + Ninja with clang-cl
mklink /J game\vfs\PS3_GAME game\base
run.bat            # PS3_VFS_ROOT=game/vfs, log in out\run.log
```

Keyboard: Enter = Start, Tab = Select, arrows = D-pad/left stick, Z = Cross (confirm), X = Circle (back), A = Square, S = Triangle, Q/W = L1/R1, 1/2 = L2/R2, 3/4 = L3/R3, I/J/K/L = right stick. **4 (R3) toggles the in-stage camera zoom** between the whole map and the close view. A controller (Xbox, PlayStation, Switch Pro or generic) replaces the keyboard when connected.

## Port-specific code

- [src/port_resc.c](src/port_resc.c): cellResc overrides. The game renders 1920x1080 with 2x AA into an offscreen surface and presents it through RESC; this registers RESC's display buffers, makes the surface the backend's scanout and queues the flip into the game's command buffer. `cellRescSetWaitFlip` really waits for the flip: as a no-op the game ran ahead, the FIFO drain ran past flips, and frames were shown half drawn (HUD, pause menu and player flickering from the lobby on).
- [patches/ps3recomp](patches/ps3recomp): changes to the ps3recomp D3D12 backend, kept as a patch until they go upstream:
  - scaled composite of an offscreen scanout onto the backbuffer;
  - persistent offscreen scanout, so flips present full frames and clear boundaries do not (this fixed the flicker); the main loop's flip ticker presents at every flip in that mode;
  - `GCM_CATCHUP_LOG=1` logs each flip the FIFO drain runs past (frames mixed in one present);
  - fragment-program inline constants go to `fp_constants[]` in b1, filled per draw, instead of HLSL literals: the pipeline cache is keyed on the code alone, so every draw of a program used the constants of the first one compiled and all eight colours on the character colour screen were the same palette (`FP_LITERAL=1` restores the literals);
  - `cellFsReaddir` clears the entry at the end of a directory: the game read the stale last name again, listed each DLC folder's last file twice (its player module eight times), built 29 character entries for 12 and the character-select panel overran its 16 slots and ran the heap out of memory ("Change Characters" closed the game);
  - executes a full draw batch instead of dropping draws past `MAX_DRAWS`;
  - X16 textures are R16_UNORM presented as {A,R,G,B} = {X,1,X,1}, as in RPCS3 (the text strings were white boxes).
  - texture -> render-target aliases (`rsx_d3d12_alias_texture_to_rt`, `TEX_ALIAS`): the menu UI layer is copied by the CPU from RT 0x02AF9800 to 0x0443C000, which on the host GPU only copied zeros.
  - culling honours SHADER_WINDOW origin: with origin bottom the front face is flipped (the menu's 3D book pages were culled as back faces).
  - diagnostics: `RSX_CAP_ALPHA=1` (capture alpha), `RSX_DBG_VTX=<tex offset>` (dump quad vertices), `TEX_ALIAS_OPAQUE=1`.
  - `SPU_NULL_CALL_RETURN=1`: an SPU call through a null function pointer returns 0 instead of stopping the SPU.
  - online: psnr matchmaking for sceNpMatching2 and signaling, and an RPCN client (`libs/network/rpcn/`, new files: when regenerating the patch, `git -C ext/ps3recomp add -N libs/network/rpcn` first so `git diff` includes them).
- [stubs.cpp](stubs.cpp): finds the installed firmware (`PS3_DEV_FLASH`) and turns on `SPU_INTERP_UNLIFTED` for the ATRAC decoder.
- [src/port_settings.c](src/port_settings.c): applies `config.ini` to the game. It reads the resolution and VSync before the renderer starts, then watches the file. It subclasses the game window for the title, Esc, F11, Alt+Enter and F1. Borderless fullscreen keeps the picture's shape over a black backdrop window, and the volume goes through the process's Windows audio session.
- `PAD_FOCUS_ONLY=1` (runtime patch): the controller only reaches the game while its window is in front, as the keyboard already did.
- [src/port_debug.c](src/port_debug.c): `CHD_DEBUG=<file>` starts a debug console that reads commands from that file and writes the answers to `<file>.out`: `mem <ea> [len]`, `dump <ea> <len> <host path>`, `poke8 <ea> <val>` (addresses in hex) and `trophy <id>`.
- [src/port_mods.c](src/port_mods.c): the `mods` folder. It lists the files once at start, and the runtime asks it for each path it opens (`ps3_vfs_override`, in the runtime patch).
- [src/port_fixes.c](src/port_fixes.c): optional fixes to the game, off by default. For the Fool's Tablet and Simon's fireball, `patch_translated_code` in [tools/install.py](tools/install.py) adds one call each to the translated code on every build (building by hand skips them, and the settings then do nothing).
- [tools/capture_window.ps1](tools/capture_window.ps1), [tools/flicker_probe.ps1](tools/flicker_probe.ps1): screenshot the game window; sample frames to spot flicker.
- `RSX_CAP=<frame>:1 RSX_CAP_DIR=out\rsxcap`: the backend's frame capture (every draw, texture format and render target of one frame).

## Status

Works, checked on Windows 11:
- The game starts, shows its menus without flicker, runs at 60 FPS or more, and saves and loads progress.
- **Chapters 1, 9 and 10 load and play**, including when one is started after another. Until 0.1.4 the game could freeze on a later start of chapter 9 or 10; 0.1.5 fixed the cause.
- Sound effects, voices and music, once the PS3 firmware is installed (the installer does it). Without the firmware there is no sound.
- The DLC, and mods that replace the game's files: the Brazilian Portuguese translation made for the PS3 version works as a mod.

Reported by players, not yet tested by us:
- Online play over RPCN between two PCs works, with occasional crashes after a mission.

Not checked yet:
- The other chapters, and every chapter played to its end.
- Mods in online play, and how replaced music sounds.

Open reports we can't reproduce:
- The screen flashes green for one player.
- The game stops when the grimoire is opened in chapter 1, for a player with an AMD Radeon.

If something goes wrong, please [open an issue](https://github.com/mpolizel/CHDPS3Recomp/issues/new) with `out\run.log`, or `out\run-previous.log` if you already opened the game again.

## Notes

- The full-version check (`sceNpDrmVerifyUpgradeLicense`) answers as the console does: the licence is there when `licenses/UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap` is ([src/port_licence.c](src/port_licence.c)). Before, ps3recomp had no handler and an unresolved import answers OK, so every copy ran as the full game.
- The game loads its characters, enemies and shots as PRX modules (`dynamic/`, `dlc/*/dll/`), lifted besides the EBOOT (see step 4).
- ps3recomp's `lift_prx.py` gained the REL24/REL14/ADDR64/ADDR16_LO_DS relocations (and a corrected REL64) the game's modules use.

## License

This project's own source is under the MIT license in [LICENSE](LICENSE). The parts it builds on keep their own terms:
- [ps3recomp](https://github.com/sp00nznet/ps3recomp) is MIT (`ext/ps3recomp/LICENSE`), and the changes in `patches/` apply to it. The libraries it carries keep theirs, such as the ATRAC3 decoder (LGPL-2.1);
- the [Recomp Achievements](https://github.com/elripalda/RecompAchievements) SDK has its own licence (`ext/rl-achievements/LICENSE`);
- `third_party/psnr` is MIT (`third_party/psnr/LICENSE`).

None of these cover the game data, which is not distributed here.

---

<p align="center">
  Enjoying Castlevania: Harmony of Despair PS3 Recomp? <a href="https://buymeacoffee.com/mpolizel"><b>☕ Buy me a coffee</b></a> to help
  bring the next game to native Recomp.
</p>
