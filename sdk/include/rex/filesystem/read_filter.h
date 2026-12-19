/**
 * Port 630 (nier-nx 5059f620, 2026-12-08; LoLrD/nier-nx): an app's filter of what the game reads from its files. Called
 * by XFile::Read after every read that returned bytes, with the file's entry, the read's offset in the file and the bytes
 * as the game's buffer holds them, before the memory watches see them: the app may change them in place (nier-nx puts
 * its translation in place of the English files inside layer1.cpk and its Switch button prompts in COMMON*.2DP). None set
 * (the default): nothing, as before. A filter runs on the reading thread, at every read: it returns at once for a file it
 * does not want.
 */
#pragma once

#include <cstdint>
#include <span>

namespace rex::filesystem {

class Entry;

using ReadFilter = void (*)(Entry& entry, uint64_t offset, std::span<uint8_t> data);

void SetReadFilter(ReadFilter filter);
ReadFilter GetReadFilter();

}  // namespace rex::filesystem
