#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass prepare_reactivity. Do not edit.
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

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

layout(binding = 1, std140) uniform cbNvnDims_t
{
    ivec4 iSpdMipDims[3];
    ivec4 iMaskDims;
    ivec4 iFarthestDepthDims;
    vec4 fMvDecode;
    vec4 fMvEncoding;
    ivec4 iDepthDims;
    vec4 fNativeOffSq[3];
    vec4 fNativeBoxW[3];
    vec4 fNativeLanczosW[3];
    vec4 fU0;
    vec4 fU1;
    vec4 fU2;
    vec4 fU3;
    vec4 fU4;
    vec4 fU5;
    vec4 fXc2Tmaa0;
    vec4 fXc2Tmaa1;
    vec4 fXc2Tmaa2;
} cbNvnDims;

layout(binding = 0, std430) buffer Fsr3ReconDepth_t
{
    uint data[];
} g_ReconDepth;

layout(binding = 0) uniform sampler2D r_accumulation;
layout(binding = 0, r8) uniform writeonly image2D rw_accumulation;
layout(binding = 1) uniform sampler2D r_shading_change;
layout(binding = 2) uniform sampler2D r_current_luma;
layout(binding = 1, r8) uniform writeonly image2D rw_new_locks;
layout(binding = 3) uniform sampler2D r_dilated_motion_vectors;
layout(binding = 4) uniform sampler2D r_dilated_depth;
layout(binding = 2, rgba8) uniform writeonly image2D rw_dilated_reactive_masks;

shared float g_fXc2fsrLumaTile[100];

void main()
{
    do
    {
        uint _1514 = (gl_WorkGroupID.z * 16u) + gl_WorkGroupID.x;
        if ((_1514 * 8u) >= uint(cbFSR3Upscaler.iRenderSize.x))
        {
            break;
        }
        ivec2 _1550 = (ivec2(uvec2(_1514, gl_WorkGroupID.y)) * ivec2(8)) - ivec2(1);
        int _1553 = int(gl_LocalInvocationIndex & 7u);
        int _1556 = int(gl_LocalInvocationIndex >> 3u);
        ivec2 _1627 = _1550 + ivec2(_1553, _1556);
        int _1630 = cbFSR3Upscaler.iRenderSize.x - 1;
        int _1638 = cbFSR3Upscaler.iRenderSize.y - 1;
        g_fXc2fsrLumaTile[(_1556 * 10) + _1553] = texelFetch(r_current_luma, ivec2(max(0, min(_1627.x, _1630)), max(0, min(_1627.y, _1638))), 0).x;
        if (gl_LocalInvocationIndex < 36u)
        {
            uint _1574 = gl_LocalInvocationIndex - 20u;
            ivec2 _2994;
            if (gl_LocalInvocationIndex < 20u)
            {
                _2994 = ivec2(int(8u + (gl_LocalInvocationIndex & 1u)), int(gl_LocalInvocationIndex >> 1u));
            }
            else
            {
                _2994 = ivec2(int(_1574 & 7u), int(8u + (_1574 >> 3u)));
            }
            ivec2 _1689 = _1550 + _2994;
            g_fXc2fsrLumaTile[(_2994.y * 10) + _2994.x] = texelFetch(r_current_luma, ivec2(max(0, min(_1689.x, _1630)), max(0, min(_1689.y, _1638))), 0).x;
        }
        barrier();
        ivec2 _1488 = ivec2(gl_GlobalInvocationID.xy + uvec2(gl_WorkGroupID.z * 128u, 0u));
        vec2 _1795 = vec2(_1488) + vec2(0.5);
        vec2 _1799 = _1795 * cbNvnDims.fU4.xy;
        vec2 _1865 = texelFetch(r_dilated_motion_vectors, _1488, 0).xy;
        float _1914 = cbFSR3Upscaler.fDeviceToViewDepth.y / (texelFetch(r_dilated_depth, _1488, 0).x - cbFSR3Upscaler.fDeviceToViewDepth.x);
        float _1958 = _1914 * cbFSR3Upscaler.fViewSpaceToMetersFactor;
        float _2130 = length(_1865 * vec2(3840.0, 2160.0));
        vec2 _1977 = ((_1799 + (_1865 * float(_2130 > mix(0.25, 0.75, clamp(min(_1958, 65504.0) * 0.00999999977648258209228515625, 0.0, 1.0))))) * cbNvnDims.fU1.xy) - vec2(0.5);
        vec2 _2134 = fract(_1977);
        ivec2 _1982 = ivec2(floor(_1977));
        float _1989 = _2134.x;
        float _1990 = 1.0 - _1989;
        float _1992 = _2134.y;
        float _1993 = 1.0 - _1992;
        float _1994 = _1990 * _1993;
        float _2001 = _1989 * _1993;
        float _2008 = _1990 * _1992;
        float _2014 = _1989 * _1992;
        int _2179 = max(0, min(_1982.x, _1630));
        int _2189 = max(0, min(_1982.y, _1638));
        uvec2 _2199 = uvec2(cbFSR3Upscaler.iRenderSize);
        bool _3044;
        float _3048;
        float _3052;
        if (all(lessThan(uvec2(ivec2(_2179, _2189)), _2199)))
        {
            bool _3045;
            float _3049;
            float _3053;
            if (_1994 > 0.0006099999882280826568603515625)
            {
                float _2237 = cbFSR3Upscaler.fDeviceToViewDepth.y / (uintBitsToFloat(g_ReconDepth.data[(uint(_2189) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_2179)]) - cbFSR3Upscaler.fDeviceToViewDepth.x);
                float _2046 = _1914 - _2237;
                bool _2050 = true && (_2046 > 1.1754943508222875079687365372222e-38);
                float _3054;
                if (_2050)
                {
                    _3054 = clamp(((1.3699999726668465882539749145508e-05 * length(vec2(cbFSR3Upscaler.iRenderSize) * 0.5)) * max(_1914, _2237)) / _2046, 0.0, 1.0) * _1994;
                }
                else
                {
                    _3054 = 0.0;
                }
                _3053 = _3054;
                _3049 = _2050 ? _1994 : 0.0;
                _3045 = _2050;
            }
            else
            {
                _3053 = 0.0;
                _3049 = 0.0;
                _3045 = true;
            }
            _3052 = _3053;
            _3048 = _3049;
            _3044 = _3045;
        }
        else
        {
            _3052 = 0.0;
            _3048 = 0.0;
            _3044 = true;
        }
        float _3596;
        float _3597;
        bool _3598;
        if (_3044)
        {
            ivec2 _3524 = _1982 + ivec2(1, 0);
            int _3529 = max(0, min(_3524.x, _1630));
            int _3535 = max(0, min(_3524.y, _1638));
            float _3592;
            float _3593;
            bool _3594;
            if (all(lessThan(uvec2(ivec2(_3529, _3535)), _2199)))
            {
                float _3588;
                float _3589;
                bool _3590;
                if (_2001 > 0.0006099999882280826568603515625)
                {
                    float _3566 = cbFSR3Upscaler.fDeviceToViewDepth.y / (uintBitsToFloat(g_ReconDepth.data[(uint(_3535) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_3529)]) - cbFSR3Upscaler.fDeviceToViewDepth.x);
                    float _3567 = _1914 - _3566;
                    bool _3569 = _3044 && (_3567 > 1.1754943508222875079687365372222e-38);
                    float _3585;
                    float _3586;
                    if (_3569)
                    {
                        _3585 = _3052 + (clamp(((1.3699999726668465882539749145508e-05 * length(vec2(cbFSR3Upscaler.iRenderSize) * 0.5)) * max(_1914, _3566)) / _3567, 0.0, 1.0) * _2001);
                        _3586 = _3048 + _2001;
                    }
                    else
                    {
                        _3585 = _3052;
                        _3586 = _3048;
                    }
                    _3588 = _3585;
                    _3589 = _3586;
                    _3590 = _3569;
                }
                else
                {
                    _3588 = _3052;
                    _3589 = _3048;
                    _3590 = _3044;
                }
                _3592 = _3588;
                _3593 = _3589;
                _3594 = _3590;
            }
            else
            {
                _3592 = _3052;
                _3593 = _3048;
                _3594 = _3044;
            }
            _3596 = _3592;
            _3597 = _3593;
            _3598 = _3594;
        }
        else
        {
            _3596 = _3052;
            _3597 = _3048;
            _3598 = _3044;
        }
        float _3686;
        float _3687;
        bool _3688;
        if (_3598)
        {
            ivec2 _3614 = _1982 + ivec2(0, 1);
            int _3619 = max(0, min(_3614.x, _1630));
            int _3625 = max(0, min(_3614.y, _1638));
            float _3682;
            float _3683;
            bool _3684;
            if (all(lessThan(uvec2(ivec2(_3619, _3625)), _2199)))
            {
                float _3678;
                float _3679;
                bool _3680;
                if (_2008 > 0.0006099999882280826568603515625)
                {
                    float _3656 = cbFSR3Upscaler.fDeviceToViewDepth.y / (uintBitsToFloat(g_ReconDepth.data[(uint(_3625) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_3619)]) - cbFSR3Upscaler.fDeviceToViewDepth.x);
                    float _3657 = _1914 - _3656;
                    bool _3659 = _3598 && (_3657 > 1.1754943508222875079687365372222e-38);
                    float _3675;
                    float _3676;
                    if (_3659)
                    {
                        _3675 = _3596 + (clamp(((1.3699999726668465882539749145508e-05 * length(vec2(cbFSR3Upscaler.iRenderSize) * 0.5)) * max(_1914, _3656)) / _3657, 0.0, 1.0) * _2008);
                        _3676 = _3597 + _2008;
                    }
                    else
                    {
                        _3675 = _3596;
                        _3676 = _3597;
                    }
                    _3678 = _3675;
                    _3679 = _3676;
                    _3680 = _3659;
                }
                else
                {
                    _3678 = _3596;
                    _3679 = _3597;
                    _3680 = _3598;
                }
                _3682 = _3678;
                _3683 = _3679;
                _3684 = _3680;
            }
            else
            {
                _3682 = _3596;
                _3683 = _3597;
                _3684 = _3598;
            }
            _3686 = _3682;
            _3687 = _3683;
            _3688 = _3684;
        }
        else
        {
            _3686 = _3596;
            _3687 = _3597;
            _3688 = _3598;
        }
        float _3776;
        float _3777;
        bool _3778;
        if (_3688)
        {
            ivec2 _3704 = _1982 + ivec2(1);
            int _3709 = max(0, min(_3704.x, _1630));
            int _3715 = max(0, min(_3704.y, _1638));
            float _3772;
            float _3773;
            bool _3774;
            if (all(lessThan(uvec2(ivec2(_3709, _3715)), _2199)))
            {
                float _3768;
                float _3769;
                bool _3770;
                if (_2014 > 0.0006099999882280826568603515625)
                {
                    float _3746 = cbFSR3Upscaler.fDeviceToViewDepth.y / (uintBitsToFloat(g_ReconDepth.data[(uint(_3715) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_3709)]) - cbFSR3Upscaler.fDeviceToViewDepth.x);
                    float _3747 = _1914 - _3746;
                    bool _3749 = _3688 && (_3747 > 1.1754943508222875079687365372222e-38);
                    float _3765;
                    float _3766;
                    if (_3749)
                    {
                        _3765 = _3686 + (clamp(((1.3699999726668465882539749145508e-05 * length(vec2(cbFSR3Upscaler.iRenderSize) * 0.5)) * max(_1914, _3746)) / _3747, 0.0, 1.0) * _2014);
                        _3766 = _3687 + _2014;
                    }
                    else
                    {
                        _3765 = _3686;
                        _3766 = _3687;
                    }
                    _3768 = _3765;
                    _3769 = _3766;
                    _3770 = _3749;
                }
                else
                {
                    _3768 = _3686;
                    _3769 = _3687;
                    _3770 = _3688;
                }
                _3772 = _3768;
                _3773 = _3769;
                _3774 = _3770;
            }
            else
            {
                _3772 = _3686;
                _3773 = _3687;
                _3774 = _3688;
            }
            _3776 = _3772;
            _3777 = _3773;
            _3778 = _3774;
        }
        else
        {
            _3776 = _3686;
            _3777 = _3687;
            _3778 = _3688;
        }
        float _2999;
        if (_3778 && (_3777 > 0.0))
        {
            _2999 = clamp(1.0 - (_3776 / _3777), 0.0, 1.0);
        }
        else
        {
            _2999 = 0.0;
        }
        float _2340 = max(0.0, clamp(textureLod(r_shading_change, max(vec2(0.5), min((_1799 - cbNvnDims.fU0.zw) * cbNvnDims.fU2.xy, cbNvnDims.fU2.xy - vec2(0.5))) * cbNvnDims.fU2.zw, 0.0).x * cbFSR3Upscaler.fShadingChangeScale, 0.0, 1.0));
        vec2 _2364 = _1799 + _1865;
        ivec2 _2369 = ivec2(_2364 * cbNvnDims.fU1.xy);
        float _2433 = (cbFSR3Upscaler.fDeviceToViewDepth.y / (texelFetch(r_dilated_depth, _2369, 0).x - cbFSR3Upscaler.fDeviceToViewDepth.x)) * cbFSR3Upscaler.fViewSpaceToMetersFactor;
        float _2501 = max(_2433, _1958);
        float _3000;
        if (_2501 != 0.0)
        {
            _3000 = min(_2433, _1958) / _2501;
        }
        else
        {
            _3000 = 0.0;
        }
        float _2599 = _2364.x;
        bool _2600 = _2599 >= 0.0;
        bool _2606;
        if (_2600)
        {
            _2606 = _2599 <= 1.0;
        }
        else
        {
            _2606 = _2600;
        }
        bool _2618;
        if (_2606)
        {
            float _2609 = _2364.y;
            bool _2610 = _2609 >= 0.0;
            bool _2616;
            if (_2610)
            {
                _2616 = _2609 <= 1.0;
            }
            else
            {
                _2616 = _2610;
            }
            _2618 = _2616;
        }
        else
        {
            _2618 = _2606;
        }
        float _3001;
        if (_2618)
        {
            _3001 = clamp(textureLod(r_accumulation, max(vec2(0.5), min(_2364 * cbNvnDims.fU3.xy, cbNvnDims.fU3.xy - vec2(0.5))) * cbNvnDims.fU1.zw, 0.0).x, 0.0, 1.0);
        }
        else
        {
            _3001 = 0.0;
        }
        float _2663 = mix(_3001, 0.0, _2340);
        float _2676 = mix(_2663, min(-0.3333333432674407958984375, _2663), _2999);
        float _2587 = _2676 * float(round(_2676 * 100.0) > 1.0);
        imageStore(rw_accumulation, _1488, vec4(clamp(_2587 + 0.3333333432674407958984375, 0.0, 1.0), 0.0, 0.0, 0.0));
        imageStore(rw_dilated_reactive_masks, _1488, vec4(max(((1.0 - clamp(length(texelFetch(r_dilated_motion_vectors, _2369, 0).xy * vec2(3840.0, 2160.0)) / _2130, 0.0, 1.0)) * _3000) * clamp(_2130 * 0.100000001490116119384765625, 0.0, 1.0), 0.0), _2999, _2340, _2587));
        float _3035;
        do
        {
            ivec2 _2722 = _1488 - _1550;
            int _2728 = (_2722.y * 10) + _2722.x;
            int _3316 = _2728 + (-11);
            int _3339 = _2728 + (-10);
            int _3368 = _2728 + (-9);
            int _3394 = _2728 + (-1);
            int _3420 = _2728 + 1;
            int _3446 = _2728 + 9;
            int _3469 = _2728 + 10;
            int _3498 = _2728 + 11;
            float _3505 = min(min(min(min(min(min(min(min(min(3.4028234663852885981170418348452e+38, g_fXc2fsrLumaTile[_2728]), g_fXc2fsrLumaTile[_3316]), g_fXc2fsrLumaTile[_3339]), g_fXc2fsrLumaTile[_3368]), g_fXc2fsrLumaTile[_3394]), g_fXc2fsrLumaTile[_3420]), g_fXc2fsrLumaTile[_3446]), g_fXc2fsrLumaTile[_3469]), g_fXc2fsrLumaTile[_3498]);
            float _3508 = max(max(max(max(max(max(max(max(max(1.1754943508222875079687365372222e-38, g_fXc2fsrLumaTile[_2728]), g_fXc2fsrLumaTile[_3316]), g_fXc2fsrLumaTile[_3339]), g_fXc2fsrLumaTile[_3368]), g_fXc2fsrLumaTile[_3394]), g_fXc2fsrLumaTile[_3420]), g_fXc2fsrLumaTile[_3446]), g_fXc2fsrLumaTile[_3469]), g_fXc2fsrLumaTile[_3498]);
            float _2767 = 1.0 / (_3508 - _3505);
            bool _2783 = (abs(g_fXc2fsrLumaTile[_3316] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375;
            float _3059;
            float _3060;
            if (_2783)
            {
                _3060 = 3.4028234663852885981170418348452e+38;
                _3059 = 0.0;
            }
            else
            {
                _3060 = min(3.4028234663852885981170418348452e+38, g_fXc2fsrLumaTile[_3316]);
                _3059 = max(0.0, g_fXc2fsrLumaTile[_3316]);
            }
            uint _4031 = _2783 ? 3u : 1u;
            uint _3093;
            float _3094;
            float _3095;
            if ((abs(g_fXc2fsrLumaTile[_3339] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3093 = _4031 | 4u;
                _3094 = _3060;
                _3095 = _3059;
            }
            else
            {
                _3093 = _4031;
                _3094 = min(_3060, g_fXc2fsrLumaTile[_3339]);
                _3095 = max(_3059, g_fXc2fsrLumaTile[_3339]);
            }
            uint _3127;
            float _3128;
            float _3129;
            if ((abs(g_fXc2fsrLumaTile[_3368] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3127 = _3093 | 8u;
                _3128 = _3094;
                _3129 = _3095;
            }
            else
            {
                _3127 = _3093;
                _3128 = min(_3094, g_fXc2fsrLumaTile[_3368]);
                _3129 = max(_3095, g_fXc2fsrLumaTile[_3368]);
            }
            uint _3161;
            float _3162;
            float _3163;
            if ((abs(g_fXc2fsrLumaTile[_3394] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3161 = _3127 | 16u;
                _3162 = _3128;
                _3163 = _3129;
            }
            else
            {
                _3161 = _3127;
                _3162 = min(_3128, g_fXc2fsrLumaTile[_3394]);
                _3163 = max(_3129, g_fXc2fsrLumaTile[_3394]);
            }
            uint _3195;
            float _3196;
            float _3197;
            if ((abs(g_fXc2fsrLumaTile[_3420] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3195 = _3161 | 32u;
                _3196 = _3162;
                _3197 = _3163;
            }
            else
            {
                _3195 = _3161;
                _3196 = min(_3162, g_fXc2fsrLumaTile[_3420]);
                _3197 = max(_3163, g_fXc2fsrLumaTile[_3420]);
            }
            uint _3229;
            float _3230;
            float _3231;
            if ((abs(g_fXc2fsrLumaTile[_3446] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3229 = _3195 | 64u;
                _3230 = _3196;
                _3231 = _3197;
            }
            else
            {
                _3229 = _3195;
                _3230 = min(_3196, g_fXc2fsrLumaTile[_3446]);
                _3231 = max(_3197, g_fXc2fsrLumaTile[_3446]);
            }
            uint _3263;
            float _3264;
            float _3265;
            if ((abs(g_fXc2fsrLumaTile[_3469] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3263 = _3229 | 128u;
                _3264 = _3230;
                _3265 = _3231;
            }
            else
            {
                _3263 = _3229;
                _3264 = min(_3230, g_fXc2fsrLumaTile[_3469]);
                _3265 = max(_3231, g_fXc2fsrLumaTile[_3469]);
            }
            uint _3297;
            float _3298;
            float _3299;
            if ((abs(g_fXc2fsrLumaTile[_3498] - g_fXc2fsrLumaTile[_2728]) * _2767) < 0.89999997615814208984375)
            {
                _3297 = _3263 | 256u;
                _3298 = _3264;
                _3299 = _3265;
            }
            else
            {
                _3297 = _3263;
                _3298 = min(_3264, g_fXc2fsrLumaTile[_3498]);
                _3299 = max(_3265, g_fXc2fsrLumaTile[_3498]);
            }
            bool _2810 = g_fXc2fsrLumaTile[_2728] > _3299;
            bool _2818;
            if (!_2810)
            {
                _2818 = g_fXc2fsrLumaTile[_2728] < _3298;
            }
            else
            {
                _2818 = _2810;
            }
            if (false == _2818)
            {
                _3035 = 0.0;
                break;
            }
            bool _2825 = (_3297 & 23u) == 23u;
            bool _2832;
            if (!_2825)
            {
                _2832 = (_3297 & 45u) == 45u;
            }
            else
            {
                _2832 = _2825;
            }
            bool _2839;
            if (!_2832)
            {
                _2839 = (_3297 & 209u) == 209u;
            }
            else
            {
                _2839 = _2832;
            }
            bool _2846;
            if (!_2839)
            {
                _2846 = (_3297 & 417u) == 417u;
            }
            else
            {
                _2846 = _2839;
            }
            if (_2846)
            {
                _3035 = 0.0;
                break;
            }
            _3035 = 1.0 - (_3505 / _3508);
            break;
        } while(false);
        if (_3035 > 0.00999999977648258209228515625)
        {
            imageStore(rw_new_locks, ivec2(floor(((_1795 - cbFSR3Upscaler.fJitter) / vec2(cbFSR3Upscaler.iRenderSize)) * vec2(cbFSR3Upscaler.iUpscaleSize))), vec4(_3035, 0.0, 0.0, 0.0));
        }
        break;
    } while(false);
}

