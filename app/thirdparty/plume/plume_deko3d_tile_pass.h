#pragma once
// Port 1229 (fh1-nx, KazekiKitten: fh1_dk_tiled_cache, fh1_dk_destinos.cpp's ActivarTiledCacheSiToca and fh1_dk_peligros.h's tile
// sizes, 2026-12-26): which passes get Maxwell's tiled caching. sasrt_gpu_tiled_cache turns it on for whole command lists, in tiles of
// deko3d's one size, and its own measurements disagree game by game: a clear, a copy pass and a full-screen triangle pay the binning
// and get nothing back, and three 64-bit targets do not fit the GPU's 256 KB cache at 128 x 128. Here only a pass with depth, of some
// size, from its Nth draw on, with tiles its targets fit in; every other command turns it off first.
#include <cstdint>

namespace plume {

struct Deko3DTilePass {
    static constexpr uint32_t kMinWidth = 512, kMinHeight = 320;
    static constexpr uint32_t kMostTurns = 4;  // a pass whose barriers turn it off this often gets no more: each is a flush

    bool on = false;           // the command list has it on now
    uint32_t left = 0;         // the draws up to the one that turns it on, that one included; 0: this pass gets none
    uint32_t turns = 0;        // times this pass turned it on
    uint32_t width = 0, height = 0;                // this pass's tile
    uint32_t listWidth = 0, listHeight = 0;        // the size this list last wrote (0: none yet)

    // Colour and depth of one tile in 64 KB, as fh1-nx has them.
    static void TileSize(uint32_t bytesPerPixel, uint32_t &w, uint32_t &h) {
        w = bytesPerPixel <= 8 ? 128 : bytesPerPixel <= 32 ? 64 : 32;
        h = bytesPerPixel <= 4 ? 128 : bytesPerPixel <= 16 ? 64 : 32;
    }

    void StartList() { *this = {}; }

    // New targets are bound (it is off then). draws: the option, 0 = no pass gets it.
    void StartPass(uint32_t draws, uint32_t targetWidth, uint32_t targetHeight, bool hasDepth, uint32_t bytesPerPixel) {
        turns = 0;
        left = draws && hasDepth && targetWidth >= kMinWidth && targetHeight >= kMinHeight ? draws : 0;
        if (left)
            TileSize(bytesPerPixel, width, height);
    }
    void Refuse() { left = 0; }

    // Before a draw: whether it is to be turned on for it.
    bool Draw() {
        if (on || !left)
            return false;
        if (left > 1) {
            --left;
            return false;
        }
        if (turns >= kMostTurns) {
            left = 0;
            return false;
        }
        ++turns;
        on = true;
        return true;
    }
    // Whether the tile size has to be written before it is turned on.
    bool NewSize() {
        if (width == listWidth && height == listHeight)
            return false;
        listWidth = width;
        listHeight = height;
        return true;
    }
};

}  // namespace plume
