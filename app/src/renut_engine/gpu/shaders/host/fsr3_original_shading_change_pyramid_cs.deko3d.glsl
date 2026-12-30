#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass shading_change_pyramid. Do not edit.
#if defined(GL_EXT_control_flow_attributes)
#extension GL_EXT_control_flow_attributes : require
#define SPIRV_CROSS_FLATTEN [[flatten]]
#define SPIRV_CROSS_BRANCH [[dont_flatten]]
#define SPIRV_CROSS_UNROLL [[unroll]]
#define SPIRV_CROSS_LOOP [[dont_unroll]]
#else
#define SPIRV_CROSS_FLATTEN
#define SPIRV_CROSS_BRANCH
#define SPIRV_CROSS_UNROLL
#define SPIRV_CROSS_LOOP
#endif
layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(binding = 0, std140) uniform cbFSR3UPSCALER_t
{
    ivec2 iRenderSize;
    ivec2 iPreviousFrameRenderSize;
    ivec2 iUpscaleSize;
    ivec2 iPreviousFrameUpscaleSize;
    ivec2 iMaxRenderSize;
    ivec2 iMaxUpscaleSize;
    vec4 fDeviceToViewDepth;
    vec2 fJitter;
    vec2 fPreviousFrameJitter;
    vec2 fMotionVectorScale;
    vec2 fDownscaleFactor;
    vec2 fMotionVectorJitterCancellation;
    float fTanHalfFOV;
    float fJitterSequenceLength;
    float fDeltaTime;
    float fDeltaPreExposure;
    float fViewSpaceToMetersFactor;
    float fFrameIndex;
    float fVelocityFactor;
    float fReactivenessScale;
    float fShadingChangeScale;
    float fAccumulationAddedPerFrame;
    float fMinDisocclusionAccumulation;
} cbFSR3Upscaler;

layout(binding = 1, std140) uniform cbSPD_t
{
    uint mips;
    uint numWorkGroups;
    uvec2 workGroupOffset;
    uvec2 renderSize;
} cbSPD;

layout(binding = 0) uniform sampler2D r_current_luma;
layout(binding = 1) uniform sampler2D r_previous_luma;
layout(binding = 2) uniform sampler2D r_dilated_motion_vectors;
layout(binding = 0, rg16f) uniform writeonly image2D rw_spd_mip0;
layout(binding = 1, rg16f) uniform writeonly image2D rw_spd_mip1;
layout(binding = 2, rg16f) uniform writeonly image2D rw_spd_mip2;

shared float spdIntermediateR[16][16];
shared float spdIntermediateG[16][16];
shared float spdIntermediateB[16][16];
shared float spdIntermediateA[16][16];

void main()
{
    uvec2 _1851 = gl_WorkGroupID.xy + cbSPD.workGroupOffset;
    uint _1853 = gl_LocalInvocationIndex % 64u;
    uint _1861 = bitfieldInsert(bitfieldExtract(_1853, 2, 3), _1853, 0, 1) + (8u * ((gl_LocalInvocationIndex >> uint(6)) % 2u));
    uint _1867 = bitfieldInsert(bitfieldExtract(_1853, 3, 3), bitfieldExtract(_1853, 1, 2), 0, 2) + (8u * (gl_LocalInvocationIndex >> uint(7)));
    vec2 _2030 = vec2(1.0) / vec2(cbFSR3Upscaler.iMaxRenderSize);
    vec4 _5960;
    vec4 _5962;
    vec4 _5972;
    vec4 _5990;
    _5990 = vec4(0.0);
    _5972 = vec4(0.0);
    _5962 = vec4(0.0);
    _5960 = vec4(0.0);
    vec4 _2098;
    vec4 _2104;
    vec4 _2110;
    vec4 _2116;
    SPIRV_CROSS_LOOP
    for (uint _5959 = 0u; _5959 < 4u; _5990 = _2116, _5972 = _2110, _5962 = _2104, _5960 = _2098, _5959++)
    {
        uvec2 _2040 = uvec2(_5959 & 1u, _5959 >> uint(1));
        uvec2 _2053 = ((_1851 * uvec2(64u)) + uvec2(_1861 * 2u, _1867 * 2u)) + (_2040 * uvec2(32u));
        vec4 _6093;
        _6093 = vec4(0.0);
        vec4 _2071;
        SPIRV_CROSS_LOOP
        for (uint _6092 = 0u; _6092 < 4u; _6093 = _2071, _6092++)
        {
            ivec2 _2385 = ivec2(vec2(ivec2(_2053 + uvec2(_6092 >> uint(1), _6092 & 1u))));
            int _2434 = cbFSR3Upscaler.iRenderSize.x - 1;
            int _2442 = cbFSR3Upscaler.iRenderSize.y - 1;
            ivec2 _6520 = ivec2(max(0, min(_2385.x, _2434)), max(0, min(_2385.y, _2442)));
            vec2 _2395 = vec2(cbFSR3Upscaler.iRenderSize);
            vec2 _2396 = (vec2(_6520) + vec2(0.5)) / _2395;
            ivec2 _2511 = ivec2(floor((_2396 + (cbFSR3Upscaler.fJitter / _2395)) * _2395));
            vec2 _2515 = vec2(cbFSR3Upscaler.iPreviousFrameRenderSize);
            vec2 _2519 = (_2396 + (cbFSR3Upscaler.fPreviousFrameJitter / _2515)) + texelFetch(r_dilated_motion_vectors, _6520, 0).xy;
            float _2569 = _2519.x;
            bool _2570 = _2569 >= 0.0;
            bool _2576;
            if (_2570)
            {
                _2576 = _2569 <= 1.0;
            }
            else
            {
                _2576 = _2570;
            }
            bool _2588;
            if (_2576)
            {
                float _2579 = _2519.y;
                bool _2580 = _2579 >= 0.0;
                bool _2586;
                if (_2580)
                {
                    _2586 = _2579 <= 1.0;
                }
                else
                {
                    _2586 = _2580;
                }
                _2588 = _2586;
            }
            else
            {
                _2588 = _2576;
            }
            float _6161;
            if (_2588)
            {
                ivec2 _2528 = ivec2(floor(_2519 * _2515));
                bool _2625 = all(greaterThanEqual(_2511, ivec2(1)));
                bool _2633;
                if (_2625)
                {
                    _2633 = all(lessThanEqual(_2511, (cbFSR3Upscaler.iRenderSize - ivec2(2))));
                }
                else
                {
                    _2633 = _2625;
                }
                float _6141;
                float _6142;
                float _6143;
                float _6144;
                float _6145;
                if (_2633)
                {
                    vec4 _2641 = textureGather(r_current_luma, vec2(_2511) * _2030);
                    vec4 _2648 = textureGather(r_current_luma, vec2(_2511 + ivec2(1)) * _2030);
                    _6145 = _2641.y;
                    _6144 = _2641.x;
                    _6143 = _2648.z;
                    _6142 = _2641.z;
                    _6141 = _2648.x;
                }
                else
                {
                    ivec2 _2763 = _2511 + ivec2(-1, 0);
                    ivec2 _2821 = _2511 + ivec2(1, 0);
                    ivec2 _2879 = _2511 + ivec2(0, -1);
                    ivec2 _2937 = _2511 + ivec2(0, 1);
                    _6145 = texelFetch(r_current_luma, ivec2(max(0, min(_2511.x, _2434)), max(0, min(_2511.y, _2442))), 0).x;
                    _6144 = texelFetch(r_current_luma, ivec2(max(0, min(_2763.x, _2434)), max(0, min(_2763.y, _2442))), 0).x;
                    _6143 = texelFetch(r_current_luma, ivec2(max(0, min(_2821.x, _2434)), max(0, min(_2821.y, _2442))), 0).x;
                    _6142 = texelFetch(r_current_luma, ivec2(max(0, min(_2879.x, _2434)), max(0, min(_2879.y, _2442))), 0).x;
                    _6141 = texelFetch(r_current_luma, ivec2(max(0, min(_2937.x, _2434)), max(0, min(_2937.y, _2442))), 0).x;
                }
                float _3043 = max(pow(_6145, 1.0), 6.099999882280826568603515625e-05);
                float _3064 = max(pow(_6144, 1.0), 6.099999882280826568603515625e-05);
                float _3085 = max(pow(_6143, 1.0), 6.099999882280826568603515625e-05);
                float _3106 = max(pow(_6142, 1.0), 6.099999882280826568603515625e-05);
                float _3127 = max(pow(_6141, 1.0), 6.099999882280826568603515625e-05);
                bool _3160 = all(greaterThanEqual(_2528, ivec2(1)));
                bool _3168;
                if (_3160)
                {
                    _3168 = all(lessThanEqual(_2528, (cbFSR3Upscaler.iPreviousFrameRenderSize - ivec2(2))));
                }
                else
                {
                    _3168 = _3160;
                }
                float _6146;
                float _6147;
                float _6148;
                float _6149;
                float _6150;
                if (_3168)
                {
                    vec4 _3176 = textureGather(r_previous_luma, vec2(_2528) * _2030);
                    vec4 _3183 = textureGather(r_previous_luma, vec2(_2528 + ivec2(1)) * _2030);
                    _6150 = _3176.y;
                    _6149 = _3176.x;
                    _6148 = _3183.z;
                    _6147 = _3176.z;
                    _6146 = _3183.x;
                }
                else
                {
                    int _3243 = cbFSR3Upscaler.iPreviousFrameRenderSize.x - 1;
                    int _3251 = cbFSR3Upscaler.iPreviousFrameRenderSize.y - 1;
                    ivec2 _3298 = _2528 + ivec2(-1, 0);
                    ivec2 _3356 = _2528 + ivec2(1, 0);
                    ivec2 _3414 = _2528 + ivec2(0, -1);
                    ivec2 _3472 = _2528 + ivec2(0, 1);
                    _6150 = texelFetch(r_previous_luma, ivec2(max(0, min(_2528.x, _3243)), max(0, min(_2528.y, _3251))), 0).x;
                    _6149 = texelFetch(r_previous_luma, ivec2(max(0, min(_3298.x, _3243)), max(0, min(_3298.y, _3251))), 0).x;
                    _6148 = texelFetch(r_previous_luma, ivec2(max(0, min(_3356.x, _3243)), max(0, min(_3356.y, _3251))), 0).x;
                    _6147 = texelFetch(r_previous_luma, ivec2(max(0, min(_3414.x, _3243)), max(0, min(_3414.y, _3251))), 0).x;
                    _6146 = texelFetch(r_previous_luma, ivec2(max(0, min(_3472.x, _3243)), max(0, min(_3472.y, _3251))), 0).x;
                }
                float _3582 = max(pow(_6150 * cbFSR3Upscaler.fDeltaPreExposure, 1.0), 6.099999882280826568603515625e-05);
                float _3603 = max(pow(_6149 * cbFSR3Upscaler.fDeltaPreExposure, 1.0), 6.099999882280826568603515625e-05);
                float _3624 = max(pow(_6148 * cbFSR3Upscaler.fDeltaPreExposure, 1.0), 6.099999882280826568603515625e-05);
                float _3645 = max(pow(_6147 * cbFSR3Upscaler.fDeltaPreExposure, 1.0), 6.099999882280826568603515625e-05);
                float _3666 = max(pow(_6146 * cbFSR3Upscaler.fDeltaPreExposure, 1.0), 6.099999882280826568603515625e-05);
                float _3962 = min(_3043, _3106);
                float _3967 = max(_3043, _3106);
                float _3972 = min(_3064, _3127);
                float _3977 = max(_3064, _3127);
                float _3982 = min(_3962, _3085);
                float _3987 = max(_3962, _3085);
                float _3992 = min(_3972, _3967);
                float _3997 = max(_3972, _3967);
                float _4002 = min(_3982, _3992);
                float _4007 = max(_3982, _3992);
                float _4012 = min(_3987, _3977);
                float _4017 = max(_3987, _3977);
                float _4022 = min(_4007, _4012);
                float _4027 = max(_4007, _4012);
                float _4032 = min(_3997, _4017);
                float _4037 = max(_3997, _4017);
                float _4042 = min(_4027, _4032);
                float _4047 = max(_4027, _4032);
                float _4215 = min(_3582, _3645);
                float _4220 = max(_3582, _3645);
                float _4225 = min(_3603, _3666);
                float _4230 = max(_3603, _3666);
                float _4235 = min(_4215, _3624);
                float _4240 = max(_4215, _3624);
                float _4245 = min(_4225, _4220);
                float _4250 = max(_4225, _4220);
                float _4255 = min(_4235, _4245);
                float _4260 = max(_4235, _4245);
                float _4265 = min(_4240, _4230);
                float _4270 = max(_4240, _4230);
                float _4275 = min(_4260, _4265);
                float _4280 = max(_4260, _4265);
                float _4285 = min(_4250, _4270);
                float _4290 = max(_4250, _4270);
                float _4295 = min(_4280, _4285);
                float _4300 = max(_4280, _4285);
                bool _3707 = min(_4037, _4290) > 1.1754943508222875079687365372222e-38;
                bool _6152;
                float _6154;
                float _6156;
                float _6158;
                if (_3707)
                {
                    float _3739 = _4002 - _4255;
                    float _3741 = abs(_3739);
                    float _4310 = max(_4002, _4255);
                    bool _3755 = _3741 < (2.0 * _4310);
                    float _6293;
                    if (_3755)
                    {
                        _6293 = sign(_3739);
                    }
                    else
                    {
                        _6293 = 0.0;
                    }
                    float _6531 = _3755 ? _4310 : 1.0;
                    float _6532 = _3755 ? _3741 : 2.0;
                    bool _3764 = _4002 < _4255;
                    float _6534 = _3764 ? _4047 : _4042;
                    float _6535 = _3764 ? _4042 : _4022;
                    float _6536 = _3764 ? _4022 : _4002;
                    bool _3773 = _6536 >= _4255;
                    float _6538 = _3773 ? _4300 : _4295;
                    float _6539 = _3773 ? _4295 : _4275;
                    float _6540 = _3773 ? _4275 : _4255;
                    float _6348 = _6536 - _6540;
                    float _6349 = abs(_6348);
                    float _6352 = max(_6536, _6540);
                    bool _6355 = (_6349 * _6531) < (_6532 * _6352);
                    float _6361;
                    if (_6355)
                    {
                        _6361 = sign(_6348);
                    }
                    else
                    {
                        _6361 = _6293;
                    }
                    float _6541 = _6355 ? _6352 : _6531;
                    float _6542 = _6355 ? _6349 : _6532;
                    bool _6362 = _6536 < _6540;
                    float _6544 = _6362 ? _6534 : _6535;
                    float _6545 = _6362 ? _6535 : _6536;
                    bool _6369 = _6545 >= _6540;
                    float _6547 = _6369 ? _6538 : _6539;
                    float _6548 = _6369 ? _6539 : _6540;
                    float _6395 = _6545 - _6548;
                    float _6396 = abs(_6395);
                    float _6399 = max(_6545, _6548);
                    bool _6402 = (_6396 * _6541) < (_6542 * _6399);
                    float _6408;
                    if (_6402)
                    {
                        _6408 = sign(_6395);
                    }
                    else
                    {
                        _6408 = _6361;
                    }
                    float _6549 = _6402 ? _6399 : _6541;
                    float _6550 = _6402 ? _6396 : _6542;
                    bool _6409 = _6545 < _6548;
                    float _6552 = _6409 ? _6544 : _6545;
                    bool _6416 = _6552 >= _6548;
                    float _6554 = _6416 ? _6547 : _6548;
                    float _6442 = _6552 - _6554;
                    float _6443 = abs(_6442);
                    float _6446 = max(_6552, _6554);
                    bool _6449 = (_6443 * _6549) < (_6550 * _6446);
                    float _6455;
                    if (_6449)
                    {
                        _6455 = sign(_6442);
                    }
                    else
                    {
                        _6455 = _6408;
                    }
                    float _6555 = _6449 ? _6446 : _6549;
                    float _6556 = _6449 ? _6443 : _6550;
                    float _6557 = (_6552 < _6554) ? (_6409 ? (_6362 ? (_3764 ? _4037 : _4047) : _6534) : _6544) : _6552;
                    float _6558 = (_6557 >= _6554) ? (_6416 ? (_6369 ? (_3773 ? _4290 : _4300) : _6538) : _6547) : _6554;
                    float _6489 = _6557 - _6558;
                    float _6490 = abs(_6489);
                    float _6493 = max(_6557, _6558);
                    bool _6496 = (_6490 * _6555) < (_6556 * _6493);
                    float _6502;
                    if (_6496)
                    {
                        _6502 = sign(_6489);
                    }
                    else
                    {
                        _6502 = _6455;
                    }
                    _6158 = _6496 ? _6493 : _6555;
                    _6156 = _6496 ? _6490 : _6556;
                    _6154 = _6502;
                    _6152 = ((((_3707 && (_3741 > 6.099999882280826568603515625e-05)) && (_6349 > 6.099999882280826568603515625e-05)) && (_6396 > 6.099999882280826568603515625e-05)) && (_6443 > 6.099999882280826568603515625e-05)) && (_6490 > 6.099999882280826568603515625e-05);
                }
                else
                {
                    _6158 = 1.0;
                    _6156 = 2.0;
                    _6154 = 0.0;
                    _6152 = _3707;
                }
                float _6160;
                if (_6152)
                {
                    _6160 = _6154 * (_6156 / _6158);
                }
                else
                {
                    _6160 = 0.0;
                }
                _6161 = _6160;
            }
            else
            {
                _6161 = 0.0;
            }
            vec4 _5878 = vec4(0.0);
            _5878.x = _6161;
            float _6165;
            if (_6161 != 0.0)
            {
                _6165 = sign(_6161);
            }
            else
            {
                _6165 = 0.0;
            }
            _5878.y = _6165;
            _5878.z = 1.0;
            _2071 = _6093 + _5878;
        }
        vec4 _2077 = _6093 * 0.25;
        imageStore(rw_spd_mip0, ivec2(((_1851 * uvec2(32u)) + uvec2(_1861, _1867)) + (_2040 * uvec2(16u))), vec4(_2077.xy, 0.0, 0.0));
        _2098 = mix(_5960, _2077, bvec4(_5959 == 0u));
        _2104 = mix(_5962, _2077, bvec4(_5959 == 1u));
        _2110 = mix(_5972, _2077, bvec4(_5959 == 2u));
        _2116 = mix(_5990, _2077, bvec4(_5959 == 3u));
    }
    spdIntermediateR[_1861][_1867] = _5960.x;
    spdIntermediateG[_1861][_1867] = _5960.y;
    spdIntermediateB[_1861][_1867] = _5960.z;
    spdIntermediateA[_1861][_1867] = _5960.w;
    groupMemoryBarrier();
    barrier();
    bool _2127 = gl_LocalInvocationIndex < 64u;
    vec4 _6015;
    if (_2127)
    {
        uint _2130 = _1861 * 2u;
        uint _2133 = _1867 * 2u;
        uint _2138 = _2130 + 1u;
        uint _2148 = _2133 + 1u;
        vec4 _4535 = (((vec4(spdIntermediateR[_2130][_2133], spdIntermediateG[_2130][_2133], spdIntermediateB[_2130][_2133], spdIntermediateA[_2130][_2133]) + vec4(spdIntermediateR[_2138][_2133], spdIntermediateG[_2138][_2133], spdIntermediateB[_2138][_2133], spdIntermediateA[_2138][_2133])) + vec4(spdIntermediateR[_2130][_2148], spdIntermediateG[_2130][_2148], spdIntermediateB[_2130][_2148], spdIntermediateA[_2130][_2148])) + vec4(spdIntermediateR[_2138][_2148], spdIntermediateG[_2138][_2148], spdIntermediateB[_2138][_2148], spdIntermediateA[_2138][_2148])) * 0.25;
        imageStore(rw_spd_mip1, ivec2(_1851 * uvec2(16u)) + ivec2(int(_1861), int(_1867)), vec4(_4535.xy, 0.0, 0.0));
        _6015 = _4535;
    }
    else
    {
        _6015 = _5960;
    }
    groupMemoryBarrier();
    barrier();
    spdIntermediateR[_1861][_1867] = _5962.x;
    spdIntermediateG[_1861][_1867] = _5962.y;
    spdIntermediateB[_1861][_1867] = _5962.z;
    spdIntermediateA[_1861][_1867] = _5962.w;
    groupMemoryBarrier();
    barrier();
    vec4 _6046;
    if (_2127)
    {
        uint _2184 = _1861 * 2u;
        uint _2187 = _1867 * 2u;
        uint _2192 = _2184 + 1u;
        uint _2202 = _2187 + 1u;
        vec4 _4761 = (((vec4(spdIntermediateR[_2184][_2187], spdIntermediateG[_2184][_2187], spdIntermediateB[_2184][_2187], spdIntermediateA[_2184][_2187]) + vec4(spdIntermediateR[_2192][_2187], spdIntermediateG[_2192][_2187], spdIntermediateB[_2192][_2187], spdIntermediateA[_2192][_2187])) + vec4(spdIntermediateR[_2184][_2202], spdIntermediateG[_2184][_2202], spdIntermediateB[_2184][_2202], spdIntermediateA[_2184][_2202])) + vec4(spdIntermediateR[_2192][_2202], spdIntermediateG[_2192][_2202], spdIntermediateB[_2192][_2202], spdIntermediateA[_2192][_2202])) * 0.25;
        imageStore(rw_spd_mip1, ivec2(_1851 * uvec2(16u)) + ivec2(int(_1861 + 8u), int(_1867)), vec4(_4761.xy, 0.0, 0.0));
        _6046 = _4761;
    }
    else
    {
        _6046 = _5962;
    }
    groupMemoryBarrier();
    barrier();
    spdIntermediateR[_1861][_1867] = _5972.x;
    spdIntermediateG[_1861][_1867] = _5972.y;
    spdIntermediateB[_1861][_1867] = _5972.z;
    spdIntermediateA[_1861][_1867] = _5972.w;
    groupMemoryBarrier();
    barrier();
    vec4 _6069;
    if (_2127)
    {
        uint _2238 = _1861 * 2u;
        uint _2241 = _1867 * 2u;
        uint _2246 = _2238 + 1u;
        uint _2256 = _2241 + 1u;
        vec4 _4987 = (((vec4(spdIntermediateR[_2238][_2241], spdIntermediateG[_2238][_2241], spdIntermediateB[_2238][_2241], spdIntermediateA[_2238][_2241]) + vec4(spdIntermediateR[_2246][_2241], spdIntermediateG[_2246][_2241], spdIntermediateB[_2246][_2241], spdIntermediateA[_2246][_2241])) + vec4(spdIntermediateR[_2238][_2256], spdIntermediateG[_2238][_2256], spdIntermediateB[_2238][_2256], spdIntermediateA[_2238][_2256])) + vec4(spdIntermediateR[_2246][_2256], spdIntermediateG[_2246][_2256], spdIntermediateB[_2246][_2256], spdIntermediateA[_2246][_2256])) * 0.25;
        imageStore(rw_spd_mip1, ivec2(_1851 * uvec2(16u)) + ivec2(int(_1861), int(_1867 + 8u)), vec4(_4987.xy, 0.0, 0.0));
        _6069 = _4987;
    }
    else
    {
        _6069 = _5972;
    }
    groupMemoryBarrier();
    barrier();
    spdIntermediateR[_1861][_1867] = _5990.x;
    spdIntermediateG[_1861][_1867] = _5990.y;
    spdIntermediateB[_1861][_1867] = _5990.z;
    spdIntermediateA[_1861][_1867] = _5990.w;
    groupMemoryBarrier();
    barrier();
    vec4 _6084;
    if (_2127)
    {
        uint _2292 = _1861 * 2u;
        uint _2295 = _1867 * 2u;
        uint _2300 = _2292 + 1u;
        uint _2310 = _2295 + 1u;
        vec4 _5213 = (((vec4(spdIntermediateR[_2292][_2295], spdIntermediateG[_2292][_2295], spdIntermediateB[_2292][_2295], spdIntermediateA[_2292][_2295]) + vec4(spdIntermediateR[_2300][_2295], spdIntermediateG[_2300][_2295], spdIntermediateB[_2300][_2295], spdIntermediateA[_2300][_2295])) + vec4(spdIntermediateR[_2292][_2310], spdIntermediateG[_2292][_2310], spdIntermediateB[_2292][_2310], spdIntermediateA[_2292][_2310])) + vec4(spdIntermediateR[_2300][_2310], spdIntermediateG[_2300][_2310], spdIntermediateB[_2300][_2310], spdIntermediateA[_2300][_2310])) * 0.25;
        imageStore(rw_spd_mip1, ivec2(_1851 * uvec2(16u)) + ivec2(int(_1861 + 8u), int(_1867 + 8u)), vec4(_5213.xy, 0.0, 0.0));
        _6084 = _5213;
    }
    else
    {
        _6084 = _5990;
    }
    groupMemoryBarrier();
    barrier();
    if (_2127)
    {
        spdIntermediateR[_1861][_1867] = _6015.x;
        spdIntermediateG[_1861][_1867] = _6015.y;
        spdIntermediateB[_1861][_1867] = _6015.z;
        spdIntermediateA[_1861][_1867] = _6015.w;
        uint _2347 = _1861 + 8u;
        spdIntermediateR[_2347][_1867] = _6046.x;
        spdIntermediateG[_2347][_1867] = _6046.y;
        spdIntermediateB[_2347][_1867] = _6046.z;
        spdIntermediateA[_2347][_1867] = _6046.w;
        uint _2355 = _1867 + 8u;
        spdIntermediateR[_1861][_2355] = _6069.x;
        spdIntermediateG[_1861][_2355] = _6069.y;
        spdIntermediateB[_1861][_2355] = _6069.z;
        spdIntermediateA[_1861][_2355] = _6069.w;
        spdIntermediateR[_2347][_2355] = _6084.x;
        spdIntermediateG[_2347][_2355] = _6084.y;
        spdIntermediateB[_2347][_2355] = _6084.z;
        spdIntermediateA[_2347][_2355] = _6084.w;
    }
    groupMemoryBarrier();
    barrier();
    if (_2127)
    {
        uint _5391 = _1861 * 2u;
        uint _5394 = _1867 * 2u;
        uint _5399 = _5391 + 1u;
        uint _5409 = _5394 + 1u;
        float _5491 = spdIntermediateR[_5391][_5394];
        float _5495 = spdIntermediateG[_5391][_5394];
        float _5499 = spdIntermediateB[_5391][_5394];
        float _5510 = spdIntermediateR[_5399][_5394];
        float _5514 = spdIntermediateG[_5399][_5394];
        float _5518 = spdIntermediateB[_5399][_5394];
        float _5529 = spdIntermediateR[_5391][_5409];
        float _5533 = spdIntermediateG[_5391][_5409];
        float _5537 = spdIntermediateB[_5391][_5409];
        float _5548 = spdIntermediateR[_5399][_5409];
        float _5552 = spdIntermediateG[_5399][_5409];
        float _5556 = spdIntermediateB[_5399][_5409];
        vec4 _5571 = (((vec4(_5491, _5495, _5499, spdIntermediateA[_5391][_5394]) + vec4(_5510, _5514, _5518, spdIntermediateA[_5399][_5394])) + vec4(_5529, _5533, _5537, spdIntermediateA[_5391][_5409])) + vec4(_5548, _5552, _5556, spdIntermediateA[_5399][_5409])) * 0.25;
        float _5612 = _5571.x;
        imageStore(rw_spd_mip2, ivec2(_1851 * uvec2(8u)) + ivec2(int(_1861), int(_1867)), vec4(_5612, _5571.y, 0.0, 0.0));
        uint _5437 = _5391 + (_1867 % 2u);
        spdIntermediateR[_5437][_5394] = _5612;
        spdIntermediateG[_5437][_5394] = _5571.y;
        spdIntermediateB[_5437][_5394] = _5571.z;
        spdIntermediateA[_5437][_5394] = _5571.w;
    }
}

