// Port 1290 (renut_depth_resolve_ms_float_ps): depth_resolve_float_ps for a multisampled depth target: sample 0's float alone,
// for the resolves whose words nothing reads.
#define DEPTH_RESOLVE_MS 1
#define DEPTH_RESOLVE_FLOAT_ONLY 1
#include "depth_resolve.hlsli"
