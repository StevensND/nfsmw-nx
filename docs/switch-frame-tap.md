# Supporting Switch Frame Tap

[Switch Frame Tap](https://github.com/TomasUribe/switch-frame-tap), by TomasUribe, shows a Switch game on a computer, with
its sound, over USB or the network. It works with many [homebrew](glossary.md#homebrew) programs as they are. Ours showed
a black picture at first and then closed. This page explains what a port has to do for it to work, so that other ports
can do the same.

Nothing here links with Switch Frame Tap or talks to it. They are four rules that a program follows on its own side, and
with the tool not installed they cost nothing.

## In short

| What goes wrong | Why | What to do |
|---|---|---|
| Black picture, or another image of the game | The tool looks for the swapchain's images (the ones the screen shows, in turns) in the program's memory and finds others of the same size | [1. All the swapchain's images in one block, alone](#1-all-the-swapchains-images-in-one-block-alone) |
| The program closes when the stream starts | The program handles its own memory faults, and libnx stops doing that with a debugger attached | [2. Keep handling faults with a debugger attached](#2-keep-handling-faults-with-a-debugger-attached) |
| The program closes with 2359-0001 when it makes its swapchain again | A thread was still asking the window for an image | [3. Stop presenting before destroying a swapchain](#3-stop-presenting-before-destroying-a-swapchain) |
| The game or the stream stutters | The tool and your heaviest thread share core 3 | [4. Leave core 3 free while streaming](#4-leave-core-3-free-while-streaming) |

Rule 1 is the one almost every port should follow. Rules 2, 3 and 4 only matter if your program does what they describe.

## How the tool reads a game

Knowing this makes the rules obvious:

1. It sits between the program and the system's display service (`vi:m` for homebrew). When the program registers its
   swapchain and presents, the tool learns the size, the format, the number of images and **the place of each image inside
   its memory block**. It does not learn the block's address.
2. It attaches to the program as a **debugger**, for a fraction of a millisecond, and then lets it go on running. It
   stays attached for as long as it streams.
3. It walks through the program's memory map, looking for memory shared with a device (the GPU) that has **exactly the
   size of the swapchain**: where the last image starts, plus the size of one image.
4. For each frame, it copies the finished image from that address, and the console's own video hardware encodes it.

If no region has that exact size, the tool tries other ways: libnx's own records of GPU memory, and then comparing
candidates while it streams. They work for many programs, but a game with dozens of render targets as big as the screen
gives it many wrong candidates. With rule 1 there is nothing to guess.

## 1. All the swapchain's images in one block, alone

The picture can be read without guessing when:

- **All the images are in one memory block**, one after another.
- **The block ends where the last image ends.** Align the start of each image, but do not add padding after the last one.
- **Nothing next to the block is mapped for the GPU.** The kernel joins neighbouring GPU memory into one entry of the
  memory map, and then no entry has the swapchain's size. Leave some ordinary memory on each side.
- **The images are not compressed**, and their format is `RGBA8_Unorm` or `BGRA8_Unorm`, up to 1920x1088.

With deko3d, the important detail is to give the block your own storage, so you decide what is beside it:

```cpp
constexpr uint32_t kImages = 3;
constexpr size_t kGuard = 0x10000;  // ordinary memory on each side, never given to the GPU

DkImageLayoutMaker lm;
dkImageLayoutMakerDefaults(&lm, device);
lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent;  // no DkImageFlags_HwCompression
lm.format = DkImageFormat_RGBA8_Unorm;
lm.dimensions[0] = width;
lm.dimensions[1] = height;
DkImageLayout layout;
dkImageLayoutInitialize(&layout, &lm);

const uint32_t size = uint32_t(dkImageLayoutGetSize(&layout));
const uint32_t align = std::max<uint32_t>(dkImageLayoutGetAlignment(&layout), DK_MEMBLOCK_ALIGNMENT);
const uint32_t step = (size + align - 1) & ~(align - 1);
const uint32_t total = step * (kImages - 1) + size;  // the last image is not padded

// A block's size must be a multiple of DK_MEMBLOCK_ALIGNMENT (4 KiB).
assert(total % DK_MEMBLOCK_ALIGNMENT == 0);

uint8_t *memory = static_cast<uint8_t *>(aligned_alloc(kGuard, ((total + kGuard - 1) & ~(kGuard - 1)) + 2 * kGuard));
uint8_t *storage = memory + kGuard;
memset(storage, 0, total);
armDCacheFlush(storage, total);

DkMemBlockMaker bm;
dkMemBlockMakerDefaults(&bm, device, total);
bm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
bm.storage = storage;
DkMemBlock block = dkMemBlockCreate(&bm);

DkImage images[kImages];
DkImage const *list[kImages];
for (uint32_t i = 0; i < kImages; i++) {
    dkImageInitialize(&images[i], &layout, block, i * step);
    list[i] = &images[i];
}
// then dkSwapchainMakerDefaults(&sm, device, nwindowGetDefault(), list, kImages) as usual

// When it is no longer needed: destroy the swapchain, then the block, and free `memory` last.
```

If there is no memory for this, use a block for each image as a fallback: the game still works, and the tool may find
them anyway.

At 1280x720 with three images, the size is 3 × 3,932,160 = **11,796,480 bytes**. You can check from inside the program
that the memory map has an entry of exactly that size:

```cpp
MemoryInfo info{};
u32 page = 0;
if (R_SUCCEEDED(svcQueryMemory(&info, &page, reinterpret_cast<u64>(storage))))
    printf("swapchain %u bytes, memory map entry %llu bytes\n", total, (unsigned long long)info.size);
```

If the second number is bigger, something next to the block is mapped for the GPU too.

**If you do not use deko3d directly.** libnx's `Framebuffer` already keeps all its images in one block. With OpenGL or
Vulkan (Mesa), the driver decides where the images go: try the tool first, because it has a method of its own for those
programs. We have only tested deko3d.

In this port: `makeIsolatedBlock` in `app/thirdparty/plume/plume_deko3d.cpp`, used by the swapchain in
`plume_deko3d_commands.cpp`.

## 2. Keep handling faults with a debugger attached

This is only for programs that define `__libnx_exception_handler` and **carry on** after a fault. Recompiled games often
do: they protect memory pages and use the fault to learn that the game has written to them.

By default, when a debugger is attached, libnx does not call your handler: the program ends at its first fault. Switch
Frame Tap counts as a debugger, so the game closes as soon as it streams. One line changes that:

```cpp
extern "C" u32 __nx_exception_ignoredebug = 1;
```

Put it in one source file, outside any namespace. Atmosphère's cheat engine also reads games through a debugger, so this
helps with it too.

In this port: `sdk/src/core/exception_handler_switch.cpp`.

## 3. Stop presenting before destroying a swapchain

This is only for programs that destroy a swapchain and make another one (a start screen and then the game, or a change of
resolution), and that present or ask for the next image from **another thread**.

If that thread asks the window for an image just after the old swapchain has let go of its images, the request fails with
2345-0021. If the error is kept and handed to the new swapchain's first request, deko3d closes the program with
2359-0001. It depends on timing: here it happened with the tool attached, which made a fault that was always there easy
to see. The order has to be:

1. Make the presenting thread finish what it is doing, and stop it from asking for more images.
2. If it is holding an image it asked for in advance, give it back with `nwindowCancelBuffer`.
3. Destroy the old swapchain.
4. Make the new one and let the thread go on.

It also helps not to trust an old error: if a request made in advance failed, ask again before giving up.

In this port: `RexSwitchPerfPresentQuiesce` in `sdk/src/ui/switch_perf.cpp`, called from `Dispositivo::DestruirCadena` in
`app/src/nfsmw/nfsmw_dk_nucleo.cpp`.

## 4. Leave core 3 free while streaming

A program gets cores 0, 1 and 2; core 3 is the system's, but homebrew can use it too, and the tool works there. If one of
your heavy threads runs on core 3, the two get in each other's way. Move that thread while something is attached:

```cpp
// About once a second, from any light thread:
u64 attached = 0;
if (R_FAILED(svcGetInfo(&attached, InfoType_DebuggerAttached, INVALID_HANDLE, 0)))
    attached = 0;

if (attached && !moved) {
    svcGetThreadCoreMask(&old_core, &old_mask, heavy_thread);
    moved = R_SUCCEEDED(svcSetThreadCoreMask(heavy_thread, -1, 0x7));  // cores 0 to 2
} else if (!attached && moved) {
    svcSetThreadCoreMask(heavy_thread, old_core, u32(old_mask));  // back where it was
    moved = false;
}
```

If nothing of yours runs on core 3, there is nothing to do.

In this port: `OverlayMain` in `sdk/src/ui/switch_perf.cpp`, with the setting `switch_stream_free_core3` (1 = only while
something is attached, 2 = always, 0 = never).

## The sound

Nothing to do. The tool takes a homebrew program's sound from the system, whether it plays through `audren` or `audout`.

## How to test it

1. Install the tool and turn on its **Network** connection, or use USB in handheld mode. Start your program from a
   forwarder or by holding R over a game: from the Album, homebrew is only streamed with the tool's option for the HOME
   menu.
2. Open the viewer **before** starting your program. This is the hardest case: the tool attaches while your first
   swapchain appears, and is still there when you make the second one.
3. Check the picture on every screen: start, menus and the game itself. A correct menu does not prove that the game is.
4. Close and open the program several times with the viewer open. A fault of timing (rule 3) does not show every time.
5. Measure the frame rate with and without the viewer.

The viewer can also record without a window, which is handy for repeating a test:

```
SwitchFrameTap.exe --headless --net <console's IP> --seconds 60 --mp4 test.mp4
```

The tool writes `sdmc:/config/switch-frame-tap/log.txt` on the console. The line to look for is this one:

```
live[1]: attached to pid 148; 1280x720, 3 slot(s); swapchain (11796480 B) at 0x2cd4d06000; ...
```

| In the log | Meaning |
|---|---|
| `swapchain (… B) at …`, with no other `swapchain:` line before it | One region has exactly the swapchain's size: rule 1 works |
| `no region of exactly … B; using the smallest device-mapped one that holds it` | The images share a larger region, or have GPU memory beside them |
| `… regions of exactly … B` | Another block of yours has the same size as the swapchain: the tool has to choose |
| `format … (not MK8's - colours unverified)` | The format is not RGBA8 or BGRA8 |

## What we have tested

With Switch Frame Tap 0.7.26, over Wi-Fi, in handheld mode at 1280x720:

- Four starts out of four with the viewer already open, with no crash.
- Menus and races received in full: 6,689 frames, none lost. With sound.
- A race at 30 FPS on the console, the same with and without the stream.

Not tested: 1080p on a TV, and USB.
