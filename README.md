<div align=center>

<img src="extras/banner.png" alt="Need for Speed: Most Wanted" width="60%">

![Nintendo Switch](https://img.shields.io/badge/Nintendo%20Switch-homebrew-E60012)
![deko3d](https://img.shields.io/badge/graphics-deko3d-5E5E5E)
[![Discord](https://img.shields.io/badge/Discord-join-5865F2?logo=discord&logoColor=white)](https://discord.gg/aCaza7xDZH)

### [Download](https://stevensnd.github.io/nfsmw-nx-installer/) · [Report a problem](https://github.com/StevensND/nfsmw-nx/issues) · [Discord](https://discord.gg/aCaza7xDZH)

</div>
<h1 align=center>Need for Speed: Most Wanted — Nintendo Switch port</h1>

A native Nintendo Switch port of the Xbox 360 version of **Need for Speed: Most Wanted** (2005).

It's not an emulator. The PowerPC code of the game's `default.xex` is statically recompiled to C++ with
[ReXGlue](https://github.com/rexglue/rexglue-sdk) and compiled for the Switch, and the game is drawn by a native
renderer on deko3d, the Switch's own graphics API. It runs at the original **30 FPS at the console's stock clocks**,
with no overclock.

> [!NOTE]
> You need your own copy of the Xbox 360 game: a disc image (`.iso`) or the extracted disc with its `default.xex`.

## Supported editions

**One NRO runs them all.** It recognises the edition from your own `default.xex`:

- **PAL**: Spanish, English, French, German and Italian
- **USA** (NTSC-U), **Japan** (NTSC-J), **Korea** (NTSC-K) and **Asia** (Traditional Chinese)
- **Fan translations**: Brazilian Portuguese (on the Spanish disc), Russian and Polish (on the English one)

The game starts in the language of your disc. If the disc has the texts of other languages, the **Language** setting of
the menu (L + R + Right) changes it: English, French, German, Italian or Spanish.

## How to install

1. Open the installer page: **https://stevensnd.github.io/nfsmw-nx-installer/**
2. Choose your format (**Disc image (.iso)** or **XEX format**, the folder with `default.xex`, `Movies` and `NFS`)
   and press **Create nfsmw-nx.zip**. Everything runs in your browser and the game files never leave your
   computer: the page detects your edition, downloads the NRO and makes the shaders from your disc.
3. Extract the downloaded `nfsmw-nx.zip` into `sdmc:/switch/`.

Your `nfsmw-nx` folder should look like this:

```text
/switch/nfsmw-nx/
  nfsmw-nx.nro
  nfsmw.toml                (settings)
  deko3d_glsl.bin           (the game's shaders, made from your disc)
  game_root/                (the files of your disc)
```

Launch with a game override (hold **R** while starting an installed title) or a forwarder. Album applet mode does
not provide enough memory. If you use a forwarder, set it to a **39-bit address space**.

I suggest using the latest version of [Sphaira](https://github.com/NaGaa95/sphaira) to generate the forwarder.

Finally **CHECK [THIS SCREENSHOT](https://i.imgur.com/W4hpDcY.jpeg)** to know which options you must use to generate
the forwarder.

> [!NOTE]
> **Updating:** when there is a new version, the main menu says so: press **L + R + Down** to download and install it. Your
> saves, settings and songs are kept.
>
> **From version 1.0.0**, open the installer page again and press **Create nfsmw-nx-update.zip**, then extract it over your
> existing folder. `nfsmw_shaders.nfsp` is no longer used and can be deleted.

> [!CAUTION]
> **The first race after** installing or updating compiles the shaders it has not used yet, so **IT CAN STUTTER
> for a few seconds**. They are saved on the SD card and later sessions start smoothly.

## Controls

Each Switch button acts as the Xbox 360 button with the same letter, so the letter in the on-screen prompts is the
button to press: **A** accepts and **B** goes back, as in other Switch games.

<div align="center">

| Switch | Xbox 360 |
| --- | --- |
| A | A |
| B | B |
| X | X |
| Y | Y |
| ZR / ZL | RT / LT |
| R / L | RB / LB |
| + | Start |
| − | Back |
| Sticks / D-pad | Sticks / D-pad |

</div>

## Menu (L + R + Right)

Press **L + R + Right** (D-pad) while playing to open it and again to close it. It is in 12 languages, and what you change
is saved for the next time. While it is open, the controls go to the menu and not to the game.

- **Picture**: antialiasing for handheld and docked (SMAA, FXAA, MSAA 2x or 4x), motion blur, the yellow filter (the
  game's "visual treatment") and the sky glow.
- **Controls**: the left stick's sensitivity (Original, High or Custom, with its dead zones) and the button layout.
- **Audio**: your own songs, shuffle, the music and car engine volumes and the pursuit music.
- **Saves**: create, restore and delete copies of your save.

The rest of the settings are in `nfsmw.toml`, next to the NRO.

### Cheats (L + R + Left)

Press **L + R + Left** (D-pad) to open the cheats, **L** and **R** to change tabs, and **+** to close them. Nothing
changes until you use them (1x is the game's own value), and the multipliers are remembered for the next time.

**Pursuit**

- **Heat level**: 1 to 5, in steps of 0.1, while driving.
- **Heat rise** and **Heat drop**: how fast the heat goes up in a pursuit, and how much it goes down after events and when
  you change the car.
- **Police count**: how many police cars each wave has, from the next pursuit or backup on. The row shows the number.
- **Backup timer** and **Freeze backup timer**: how long backup takes to arrive once it is called, a countdown that has
  started included, or stop it so that backup never arrives.
- **Strips stop police**: what spike strips do to police cars: nothing (the game's), flat tires, which leave them
  little grip, or wreck them.
- **Never busted**: the police can chase you but not bust you. It is remembered for the next time.
- **Busted timer** and **Busted speed**: how long the police need to bust you (5 seconds in the game), and the speed under
  which they can, in the units chosen in the game.
- **Busted distance**: how close a cop has to be to bust you (15 metres in the game).
- **Reset penalty**: for two seconds after you reset the car, the game lets any cop within 90 metres who is after you bust
  you at any speed and four times as fast. This makes that distance shorter, or turns the penalty off.
- **Evade timer** and **Cooldown timer**: how long you have to be out of sight before the police lose you (7 seconds in the
  game), and how long the cooldown lasts after that, one under way included.

**Car**

- **Nitrous use** and **Nitrous recharge**: how fast your nitrous runs out (0x: never) and fills up again.
- **Nitrous boost**: how hard it pushes the car.
- **Ramming weight**: how heavy your car is when it hits others. Above 1x it can also move trucks and their trailers. Its speed and handling do not change.
- **Spike-proof tires**: spike strips do nothing to your car. It is remembered for the next time.
- **Flat tire grip**: your blown tires slide but keep rolling, with this much of their grip. The game locks those wheels.
- **Reset fixes tires**: resetting the car also repairs its tires. It is remembered for the next time.

**Career**

- **Amount**, **Add money** and **Add bounty**: choose 10,000, 100,000 or 1,000,000 and add it. Bounty goes to the career
  car you are driving.
- **Unlock all cars** and **Unlock all parts**: every car and every part of the shops can be chosen, at their price in the
  career. Turning them off locks the rest again; what you bought stays. The back room's parts still need their markers.
- **Unique part marker** and **Add this marker**: choose one of the 16 kinds of part of the shops' back room and add a
  marker for it, up to three of each.
- **Impound markers**: adds the three about the police: get out of a bust, one more impound strike, release a car.
- **Rival** and **Get the rival's car**: choose a Blacklist rival, from the fifteenth to the second, and get their car as if
  you had won its pink slip. It needs a free place in the garage.

Money, bounty, markers and cars stay in your save. Before the first cheat of each session your saves are copied: you can go back to that
copy in the menu, in **Saves**.

## Your own music

Your MP3 files play in the races with the game's own song notice. Two ways to add them:

- copy them to `sdmc:/switch/nfsmw-nx/music/`;
- or link a folder of your own [MEGA](https://mega.nz) account: in the menu, **Audio > Link with MEGA**, scan the QR code
  with your phone and paste the folder's link. Songs you add to it later show up by themselves.

All the songs, yours and the game's, play in alphabetical order by title. With **Shuffle Songs**, in the menu, they play in
random order and none repeats until all of them have played.

**ZR + Right**: next song. **ZR + Left**: previous song. **ZR + Down**: pause.

By default the game changes to its own pursuit music when the police chases you. **Police Chase Music**, in the menu, turns
that off and your songs keep playing.

## Extra content

- **Black Edition**: its cars and unlocks. The Xbox 360 game has them on the disc but never turns them on.
- **Underground 2 bonus**: 10,000 when you start a career, if the console has a save of the Need for Speed Underground 2
  port.

## Resolution

**1280x720** in handheld mode, as on the Xbox 360, and **1920x1080** docked. It changes by itself when you dock or undock
the console.

## Performance

Races run at 30 FPS, the Xbox 360's frame rate. In handheld mode the port asks the system for its official 460.8 MHz GPU
mode, a standard performance configuration of the console and not an overclock.

How it went from a few frames per second to this is explained step by step in
[docs/performance-history.md](docs/performance-history.md).

## Overclocking

The port is made to run at the console's stock clocks **with no overclock**. These are the clocks it runs at by default:

<div align="center">

| Mode | CPU | GPU | Memory |
| --- | --- | --- | --- |
| Handheld | 1020 MHz | 460.8 MHz | 1331.2 MHz |
| Docked | 1020 MHz | 768 MHz | 1600 MHz |

</div>

**[GAMEPLAY USING THE DEFAULT CLOCKS](https://youtu.be/xtk1l8mpr4o?si=a5XEbRV5VwV_Ym1O)** (version 1.0.0)

> [!CAUTION]
> Overclocking pushes the console beyond what it was designed for and you do it at your own risk. An unstable memory
> overclock can corrupt the NAND or the SD card: make a backup first and test every change.

These guides explain how to do it:

- **[How to get 60 FPS](https://rentry.org/howtoget60fps)**: the tools you need (Horizon OC, Ultrahand, Status
  Monitor...) and how to set them up.
- **[Mariko guide](https://rentry.co/mariko)**: overclocking the Switch V2, Lite and OLED.
- **[Erista guide](https://rentry.co/erista)**: overclocking the original 2017 Switch.
- **[How to test stability](https://rentry.co/howtoteststability)**: how to check that your CPU, GPU and memory clocks
  are stable.

For this port:

- In Horizon OC, set the clocks with **Edit App Profile** while the game is running. The App ID is the one of the game
  you hold **R** on to launch it, or your forwarder's.
- Status Monitor shows the port's frame rate and resolution if SaltyNX is installed ([how it works](docs/console-overlays.md)).
- [Switch Frame Tap](https://github.com/TomasUribe/switch-frame-tap) can show the game on a computer, with sound
  ([what a port has to do for it](docs/switch-frame-tap.md)).

## How it works

- **The game's code is translated, not emulated.** [ReXGlue](https://github.com/rexglue/rexglue-sdk) translates every
  function of the game's program (`default.xex`) to C++, which is then compiled for the Switch. ReXGlue also gives the
  game what it expects from an Xbox 360: its system, files, audio and controllers. This port adds the Switch part:
  memory, threads, crash handling, clocks, audio output and showing the frames on screen.
- **Its own renderer.** Imitating the Xbox 360 GPU was far too slow on the Switch. Instead, the port takes the place of
  the Direct3D functions inside the game and draws each frame with deko3d.
- **Shaders translated beforehand.** The installer page translates the game's GPU programs (shaders) from your disc with
  [XenosRecomp](https://github.com/hedge-dev/XenosRecomp), DXC and SPIRV-Cross. The console compiles them the first time
  it uses each one.
- **One program for every edition.** The NRO moves the data of your `default.xex` to the layout its code expects.
- **Optimization.** The code is built with LTO and PGO, with a profile recorded on the console, and the busiest functions
  have a fixed place in memory.

## Documentation

For anyone porting another Xbox 360 game, or curious about how this one was done. **Start with
[docs/README.md](docs/README.md)**: it explains step by step how the whole port fits together, and what to read for
what you want to do. Every technical word is explained in the [glossary](docs/glossary.md).

<div align="center">

| Document | What it explains |
| --- | --- |
| [docs/glossary.md](docs/glossary.md) | Every technical word, in plain words |
| [docs/building.md](docs/building.md) | How to build the NRO and the shader file, step by step |
| [docs/porting-another-game.md](docs/porting-another-game.md) | What you can reuse for another game, and in which order to work |
| [docs/renderer.md](docs/renderer.md) | How the port draws the game with deko3d |
| [docs/platform-notes.md](docs/platform-notes.md) | Things about the Switch system that cost a lot of time to find out |
| [docs/audio-and-video.md](docs/audio-and-video.md) | The game's audio and cutscenes on the Switch |
| [docs/editions.md](docs/editions.md) | How every edition and language of the game is supported |
| [docs/measuring.md](docs/measuring.md) | How to measure performance on the console without being misled |
| [docs/performance-history.md](docs/performance-history.md) | How the frame rate went from a few FPS to about 30, step by step |

</div>

## Build

devkitA64, libnx and deko3d from [devkitPro](https://devkitpro.org), CMake, Ninja, Python, LLVM clang, and your own copy of
the game for the code generator. The whole process is in [docs/building.md](docs/building.md).

<div align="center">

| Folder | Contents |
| --- | --- |
| `app/` | The game: hooks, renderer, menu, music, audio, video, configuration, CMake project |
| `sdk/` | ReXGlue SDK with the Horizon layer and the code generator changes |
| `shaders/` | XenosRecomp with this port's changes and the tools that find the shaders in the disc |
| `pgo/` | The profile for profile guided optimization |
| `tools/` | Code generation steps, build scripts, edition support |
| `docs/` | Documentation |

</div>

## Credits

- **Electronic Arts and EA Black Box** — creators of Need for Speed: Most Wanted. This is an unofficial, fan-made
  port with no affiliation.
- **[madelrandel-blip](https://github.com/madelrandel-blip/NFSMW-Recompiled)** — NFSMW Recompiled, the recompilation
  project this port started from.
- **[ChanseyIsTheBest](https://github.com/ChanseyIsTheBest)** — renut_nx_ultimate_base, the Switch base version 2.0.0 is
  built on: the deko3d renderer, the SDK and the tools.
- **[masterspike52](https://github.com/masterspike52/reNut)** — reNut, the renderer it comes from.
- **[depende3000](https://github.com/depende3000)** — help with the [first versions of the deko3d renderer](https://github.com/StevensND/nfsmw-nx/pull/27).
- **[soaresden](https://github.com/soaresden)** — the [scripts that turn the game into French](https://github.com/StevensND/nfsmw-nx/pull/28): texts, movies and voices.
- **[RandomTask-1](https://github.com/RandomTask-1)** — the [left stick settings](https://github.com/StevensND/nfsmw-nx/pulls?q=is%3Apr+state%3Aclosed+author%3ARandomTask-1): dead zone and steering response.
- **[Tom Clay](https://github.com/rexglue/rexglue-sdk)** — the ReXGlue SDK, built on the work of the
  **[Xenia](https://xenia.jp)** team.
- **[hedge-dev](https://github.com/hedge-dev/XenosRecomp)** — XenosRecomp, the Xenos shader translator.
- **[devkitPro](https://devkitpro.org) and [switchbrew](https://github.com/switchbrew/libnx)** — devkitA64, libnx and deko3d.
- **[danfromtico](https://github.com/danfromtico/mesa-switch)** and **[NaGaa95](https://github.com/NaGaa95/mesa-switch)** — mesa-switch, the driver of version 1.0.0.
- The other libraries listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Support

**[HERE](https://linktr.ee/stevensmods)** are my social media

If you enjoy my work and want to support me:

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/stevenss)

## Legal

No affiliation with Electronic Arts. "Need for Speed" and "Need for Speed: Most Wanted" are trademarks of Electronic
Arts Inc. This repository contains no assets or program code from the original game. Users must provide their own
legally obtained copy, and the installer page makes the package from it on their own computer. Running homebrew
requires custom firmware, which violates Nintendo's ToS and can get a console banned — your call.

Source code is provided under the GPL-3.0 License (see [LICENSE](LICENSE)), inherited from NFSMW Recompiled. The SDK
changes are under the SDK's BSD-3-Clause license and the shader translator changes under MIT, so other ports
can reuse them (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
