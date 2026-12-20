# Documentation

## Start here

These documents explain how the port works, how to build it, and how to use it as a guide to port another Xbox 360
game. They are written for someone who does not know the project yet. If a word is new to you, look it up in the
[glossary](glossary.md).

## How the whole port fits together

This is the path the game follows, from the Xbox 360 disc to the Switch screen:

1. **The game's code is translated.** The game's program, `default.xex`, is written for the Xbox 360's processor. It
   is translated to C++ with [ReXGlue](glossary.md#rexglue) and compiled into an NRO for the Switch.
   See [building.md](building.md).
2. **The game gets a fake Xbox 360 around it.** When the game runs, ReXGlue gives it what it would find on an Xbox 360:
   files, memory, threads, audio and controllers. The Switch part of that is in `sdk/`.
   See [platform-notes.md](platform-notes.md).
3. **The game draws as usual, and the port draws the same thing on the Switch.** The port takes the place of the
   Direct3D functions inside the game and draws each frame with deko3d, the Switch's native graphics API.
   See [renderer.md](renderer.md).
4. **The shaders are translated ahead of time.** The game's small GPU programs are converted before playing. The
   installer page does it from the user's own disc, and the console compiles them the first time they are used.
5. **One NRO runs every edition.** It moves the data of the player's `default.xex` to the layout its code expects.
   See [editions.md](editions.md).
6. **Audio and cutscenes are decoded on the Switch.** See [audio-and-video.md](audio-and-video.md).

## What to read, depending on what you want

| You want to... | Read |
|---|---|
| Build the port yourself | [building.md](building.md) |
| Port another Xbox 360 game | [renut_nx_ultimate_base](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base), the base this port is built on, then [porting-another-game.md](porting-another-game.md) and [platform-notes.md](platform-notes.md) |
| Make a port faster | [measuring.md](measuring.md) first, then [performance-history.md](performance-history.md) |
| Support another edition or language of the game | [editions.md](editions.md) |
| Make SaltyNX (FPS, resolution, ReverseNX-RT) work with your homebrew program | [console-overlays.md](console-overlays.md) |
| Make your port work with Switch Frame Tap (the game on a computer) | [switch-frame-tap.md](switch-frame-tap.md) |

## All documents

| Document | What it explains |
|---|---|
| [glossary.md](glossary.md) | Every technical word, in plain words |
| [building.md](building.md) | How to build the NRO and the shader file, step by step |
| [porting-another-game.md](porting-another-game.md) | What you can reuse for another game, and in which order to work |
| [renderer.md](renderer.md) | How the port draws the game with deko3d |
| [platform-notes.md](platform-notes.md) | Things about the Switch system that cost a lot of time to find out |
| [audio-and-video.md](audio-and-video.md) | The game's audio and cutscenes on the Switch |
| [console-overlays.md](console-overlays.md) | How to make SaltyNX work with a homebrew program: FPS and resolution in the console overlays, and ReverseNX-RT |
| [switch-frame-tap.md](switch-frame-tap.md) | What a port has to do so Switch Frame Tap can show it on a computer |
| [editions.md](editions.md) | How every edition and language of the game is supported |
| [measuring.md](measuring.md) | How to measure performance on the console without being misled |
| [performance-history.md](performance-history.md) | How the frame rate went from a few FPS to about 30, step by step |

## Version 1.0.0

[1.0/](1.0/) keeps the documents of the first version, which are still useful for a port that draws with Vulkan:
[its renderer](1.0/native-renderer.md), [the shader translation](1.0/shaders.md), [the Mesa driver](1.0/mesa.md),
[the build options](1.0/toolchain.md) and [the build on Linux and WSL](1.0/building-linux.md). The audio, platform,
measuring and overlay documents were written for it too, and most of what they say still holds.
