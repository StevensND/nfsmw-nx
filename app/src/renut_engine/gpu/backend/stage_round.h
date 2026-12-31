// Ports 1660 to 1669 (host code round 2, 2026-12-27): the switches of plume's command stage work, and what its report says of it.
#pragma once

#include <string>

namespace renut::gpu::stage_round {

// plume's options as the keys and the in-run A/B's half say (sasrt_gpu_round.cpp ApplyPlume; a list takes them when it begins).
void Apply();
// Those of TAA's marks (ports 1995 and 1998), which may change while the game runs: TAA takes them over in every frame.
void ApplyMarks();
std::string Report();  // a part of the deko3d back end's 10 s line

}  // namespace renut::gpu::stage_round
