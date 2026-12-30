#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass accumulate_li_bil_sharp. Do not edit.
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

struct RectificationBox
{
    vec3 boxCenter;
    vec3 boxVec;
    vec3 aabbMin;
    vec3 aabbMax;
    float fBoxCenterWeight;
};

struct AccumulationPassCommonParams
{
    ivec2 iPxHrPos;
    vec2 fHrUv;
    vec2 fLrUvJittered;
    vec2 fLrUv_HwSampler;
    vec2 fMotionVector;
    vec2 fReprojectedHrUv;
    float f4KVelocity;
    float fDisocclusion;
    float fReactiveMask;
    float fShadingChange;
    float fAccumulation;
    float fLumaInstabilityFactor;
    float fFarthestDepthInMeters;
    bool bIsExistingSample;
    bool bIsNewSample;
};

struct AccumulationPassData
{
    RectificationBox clippingBox;
    vec3 fUpsampledColor;
    float fUpsampledWeight;
    vec3 fHistoryColor;
    float fHistoryWeight;
    float fLock;
    float fLockContributionThisFrame;
};

struct PairedRectificationBoxAndAccumulatedColorAndWeight
{
    vec2 boxCenterR;
    vec2 boxCenterG;
    vec2 boxCenterB;
    vec2 boxVecR;
    vec2 boxVecG;
    vec2 boxVecB;
    vec2 fBoxCenterWeight;
    vec2 fColorR;
    vec2 fColorG;
    vec2 fColorB;
    vec2 fWeight;
    float fKernelBiasSq;
    float fRectificationCurveBias;
};

struct LumaInstabilityFactorData
{
    vec4 fLumaHistory;
    float fLumaInstabilityFactor;
};

bool _7243;
float _7244;
vec2 _7245;
ivec2 _7246;
vec3 _7247;
vec4 _7794;
int _7795;
float _7796;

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

layout(binding = 0) uniform sampler2D r_input_color_jittered;
layout(binding = 1) uniform sampler2D r_internal_upscaled_color;
layout(binding = 0, rgba8) uniform writeonly image2D rw_luma_history;
layout(binding = 2) uniform sampler2D r_luma_history;
layout(binding = 1, rgba16f) uniform writeonly image2D rw_internal_upscaled_color;
layout(binding = 3) uniform sampler2D r_farthest_depth_mip1;
layout(binding = 4) uniform sampler2D r_current_luma;
layout(binding = 2, r8) uniform image2D rw_new_locks;
layout(binding = 5) uniform sampler2D r_dilated_motion_vectors;
layout(binding = 6) uniform sampler2D r_dilated_reactive_masks;

void main()
{
    uint _2598 = gl_WorkGroupID.z;
    uint _2600 = gl_NumWorkGroups.x;
    uint _2601 = _2598 * _2600;
    uint _2603 = gl_WorkGroupID.x;
    uint _2604 = _2601 + _2603;
    uint _2606 = gl_WorkGroupID.y;
    uvec2 _2607 = uvec2(_2604, _2606);
    uvec2 _2591 = _2607 * uvec2(8u);
    uvec2 _2593 = gl_LocalInvocationID.xy;
    uvec2 _2594 = _2591 + _2593;
    ivec2 _2572 = ivec2(_2594);
    AccumulationPassCommonParams _6581 = AccumulationPassCommonParams(_7246, _7245, _7245, _7245, _7245, _7245, _7244, _7244, _7244, _7244, _7244, _7244, _7244, _7243, _7243);
    vec2 _6683 = _6581.fReprojectedHrUv;
    float _6685 = _6581.fDisocclusion;
    float _6686 = _6581.fReactiveMask;
    float _6687 = _6581.fShadingChange;
    float _6688 = _6581.fAccumulation;
    float _6689 = _6581.fLumaInstabilityFactor;
    float _6690 = _6581.fFarthestDepthInMeters;
    bool _6691 = _6581.bIsExistingSample;
    bool _6692 = _6581.bIsNewSample;
    RectificationBox _6930 = RectificationBox(_7247, _7247, _7247, _7247, _7244);
    AccumulationPassData _6611 = AccumulationPassData(_6930, _7247, _7244, _7247, _7244, _7244, _7244);
    RectificationBox _6747 = _6611.clippingBox;
    vec3 _6973 = _6747.boxCenter;
    vec3 _6974 = _6747.boxVec;
    vec3 _6975 = _6747.aabbMin;
    vec3 _6976 = _6747.aabbMax;
    float _6977 = _6747.fBoxCenterWeight;
    vec2 _2716 = vec2(_2572);
    vec2 _2718 = _2716 + vec2(0.5);
    vec4 _2720 = cbNvnDims.fU0;
    vec2 _2721 = _2720.xy;
    vec2 _2722 = _2718 * _2721;
    vec2 _2728 = _2720.zw;
    vec2 _2729 = _2722 + _2728;
    vec4 _2734 = cbNvnDims.fU1;
    vec2 _2735 = _2734.xy;
    vec2 _2738 = _2734.zw;
    vec2 _2826 = _2729 * _2735;
    vec2 _2828 = _2735 - vec2(0.5);
    vec2 _2838 = min(_2826, _2828);
    vec2 _2843 = max(vec2(0.5), _2838);
    vec2 _2833 = _2843 * _2738;
    vec2 _2852 = _2722 * _2735;
    ivec2 _2853 = ivec2(_2852);
    vec4 _2861 = texelFetch(r_dilated_motion_vectors, _2853, 0);
    vec2 _2862 = _2861.xy;
    vec2 _2866 = _2862 * vec2(3840.0, 2160.0);
    float _2867 = length(_2866);
    AccumulationPassCommonParams _6724 = AccumulationPassCommonParams(_2572, _2722, _2729, _2833, _2862, _6683, _2867, _6685, _6686, _6687, _6688, _6689, _6690, _6691, _6692);
    ivec2 _6520 = _6724.iPxHrPos;
    vec2 _6521 = _6724.fHrUv;
    vec2 _6522 = _6724.fLrUvJittered;
    vec2 _6523 = _6724.fLrUv_HwSampler;
    vec2 _6524 = _6724.fMotionVector;
    float _6526 = _6724.f4KVelocity;
    float _6527 = _6724.fDisocclusion;
    float _6528 = _6724.fReactiveMask;
    float _6529 = _6724.fShadingChange;
    float _6530 = _6724.fAccumulation;
    float _6531 = _6724.fLumaInstabilityFactor;
    float _6532 = _6724.fFarthestDepthInMeters;
    bool _6534 = _6724.bIsNewSample;
    vec2 _2874 = _6521 + _6524;
    float _2883 = _2874.x;
    bool _2884 = _2883 >= 0.0;
    bool _2890;
    if (_2884)
    {
        bool _2888 = _2883 <= 1.0;
        _2890 = _2888;
    }
    else
    {
        _2890 = _2884;
    }
    bool _2902;
    if (_2890)
    {
        float _2893 = _2874.y;
        bool _2894 = _2893 >= 0.0;
        bool _2900;
        if (_2894)
        {
            bool _2898 = _2893 <= 1.0;
            _2900 = _2898;
        }
        else
        {
            _2900 = _2894;
        }
        _2902 = _2900;
    }
    else
    {
        _2902 = _2890;
    }
    AccumulationPassCommonParams _6550 = AccumulationPassCommonParams(_6520, _6521, _6522, _6523, _6524, _2874, _6526, _6527, _6528, _6529, _6530, _6531, _6532, _2902, _6534);
    ivec2 _6725 = _6550.iPxHrPos;
    vec2 _6726 = _6550.fHrUv;
    vec2 _6727 = _6550.fLrUvJittered;
    vec2 _6728 = _6550.fLrUv_HwSampler;
    vec2 _6729 = _6550.fMotionVector;
    vec2 _6730 = _6550.fReprojectedHrUv;
    float _6731 = _6550.f4KVelocity;
    bool _6738 = _6550.bIsExistingSample;
    vec4 _2755 = cbNvnDims.fU2;
    vec2 _2756 = _2755.xy;
    vec2 _2759 = _2755.zw;
    vec2 _2912 = _6727 * _2756;
    vec2 _2914 = _2756 - vec2(0.5);
    vec2 _2924 = min(_2912, _2914);
    vec2 _2929 = max(vec2(0.5), _2924);
    vec2 _2919 = _2929 * _2759;
    vec4 _2934 = textureLod(r_farthest_depth_mip1, _2919, 0.0);
    float _2935 = _2934.x;
    bool _2766 = _6738 == false;
    bool _2767 = !_2766;
    bool _2772;
    if (_2767)
    {
        float _2939 = cbFSR3Upscaler.fFrameIndex;
        bool _2770 = 0.0 == _2939;
        _2772 = _2770;
    }
    else
    {
        _2772 = _2766;
    }
    vec4 _2944 = textureLod(r_dilated_reactive_masks, _6728, 0.0);
    float _2778 = _2944.x;
    float _2948 = clamp(_2778, 0.0, 1.0);
    float _2782 = _2944.y;
    float _2952 = clamp(_2782, 0.0, 1.0);
    float _2786 = _2944.z;
    float _2956 = clamp(_2786, 0.0, 1.0);
    float _2790 = _2944.w;
    float _2960 = clamp(_2790, 0.0, 1.0);
    float _2795 = _2960 * 100.0;
    float _2796 = round(_2795);
    bool _2797 = _2796 > 1.0;
    float _2798 = float(_2797);
    float _2801 = _2960 * _2798;
    vec4 _2999 = cbNvnDims.fU4;
    vec2 _3000 = _2999.xy;
    vec2 _3001 = _2718 * _3000;
    vec4 _3004 = cbNvnDims.fU3;
    vec2 _3005 = _3004.zw;
    vec2 _3006 = _3001 + _3005;
    vec2 _3009 = _3006 + _6729;
    vec4 _3082 = textureLod(r_current_luma, _6728, 0.0);
    float _3083 = _3082.x;
    vec2 _3015 = _3004.xy;
    vec2 _3093 = _3009 * _3015;
    vec2 _3095 = _3015 - vec2(0.5);
    vec2 _3105 = min(_3093, _3095);
    vec2 _3110 = max(vec2(0.5), _3105);
    vec2 _3100 = _3110 * _2738;
    vec4 _3115 = textureLod(r_luma_history, _3100, 0.0);
    float _3119 = _3009.x;
    bool _3120 = _3119 >= 0.0;
    bool _3126;
    if (_3120)
    {
        bool _3124 = _3119 <= 1.0;
        _3126 = _3124;
    }
    else
    {
        _3126 = _3120;
    }
    bool _3138;
    if (_3126)
    {
        float _3129 = _3009.y;
        bool _3130 = _3129 >= 0.0;
        bool _3136;
        if (_3130)
        {
            bool _3134 = _3129 <= 1.0;
            _3136 = _3134;
        }
        else
        {
            _3136 = _3130;
        }
        _3138 = _3136;
    }
    else
    {
        _3138 = _3126;
    }
    vec4 _7258;
    float _7263;
    if (_3138)
    {
        bool _3037 = _2960 > 0.89999997615814208984375;
        vec4 _7262;
        float _7264;
        if (_3037)
        {
            float _3041 = _3083 * 1.0;
            vec4 _3044 = _3115 * 1.0;
            vec4 _3046 = _3044 * 1.0;
            LumaInstabilityFactorData _6483 = LumaInstabilityFactorData(_3046, 0.0);
            vec4 _6488 = _6483.fLumaHistory;
            vec4 _6486 = _6488;
            float _3176 = _6486.x;
            float _3177 = _3041 - _3176;
            float _3180 = _6486.x;
            float _3267 = max(_3041, _3180);
            bool _3255 = _3267 != 0.0;
            float _7253;
            if (_3255)
            {
                float _3272 = min(_3041, _3180);
                float _3259 = _3272 / _3267;
                _7253 = _3259;
            }
            else
            {
                _7253 = 1.0;
            }
            bool _3184 = _7253 < 1.0;
            float _7256;
            if (_3184)
            {
                float _3194 = _6486.y;
                float _3195 = _3041 - _3194;
                float _3199 = _6486.y;
                float _3295 = max(_3041, _3199);
                bool _3283 = _3295 != 0.0;
                float _7674;
                if (_3283)
                {
                    float _3300 = min(_3041, _3199);
                    float _3287 = _3300 / _3295;
                    _7674 = _3287;
                }
                else
                {
                    _7674 = 0.0;
                }
                float _3202 = sign(_3177);
                float _3204 = sign(_3195);
                bool _3205 = _3202 == _3204;
                float _7678;
                if (_3205)
                {
                    _7678 = max(_7253, _7674);
                }
                else
                {
                    _7678 = _7253;
                }
                int _3213 = 1 + 1;
                float _7745 = _6486[_3213];
                float _7746 = _3041 - _7745;
                float _7748 = _6486[_3213];
                float _7749 = max(_3041, _7748);
                bool _7750 = _7749 != 0.0;
                float _7756;
                if (_7750)
                {
                    float _7753 = min(_3041, _7748);
                    float _7754 = _7753 / _7749;
                    _7756 = _7754;
                }
                else
                {
                    _7756 = 0.0;
                }
                float _7758 = sign(_7746);
                bool _7759 = _3202 == _7758;
                float _7763;
                if (_7759)
                {
                    _7763 = max(_7678, _7756);
                }
                else
                {
                    _7763 = _7678;
                }
                int _7765 = _3213 + 1;
                float _7773 = _6486[_7765];
                float _7774 = _3041 - _7773;
                float _7776 = _6486[_7765];
                float _7777 = max(_3041, _7776);
                bool _7778 = _7777 != 0.0;
                float _7784;
                if (_7778)
                {
                    float _7781 = min(_3041, _7776);
                    float _7782 = _7781 / _7777;
                    _7784 = _7782;
                }
                else
                {
                    _7784 = 0.0;
                }
                float _7786 = sign(_7774);
                bool _7787 = _3202 == _7786;
                float _7791;
                if (_7787)
                {
                    _7791 = max(_7763, _7784);
                }
                else
                {
                    _7791 = _7763;
                }
                float _3218 = float(_7791 > _7253);
                _7256 = _3218;
            }
            else
            {
                _7256 = 0.0;
            }
            float _3221 = _6486.z;
            _6486.w = _3221;
            float _3224 = _6486.y;
            _6486.z = _3224;
            float _3227 = _6486.x;
            _6486.y = _3227;
            _6486.x = _3041;
            vec4 _3235 = _6486 / vec4(1.0);
            _6486 = _3235;
            float _3239 = _6486.w;
            bool _3240 = _3239 != 0.0;
            float _3241 = float(_3240);
            float _3242 = _7256 * _3241;
            LumaInstabilityFactorData _6504 = LumaInstabilityFactorData(_3235, _3242);
            vec4 _6484 = _6504.fLumaHistory;
            float _6485 = _6504.fLumaInstabilityFactor;
            vec2 _3312 = _6729 * vec2(3840.0, 2160.0);
            float _3313 = length(_3312);
            float _3053 = _3313 / 20.0;
            float _3317 = clamp(_3053, 0.0, 1.0);
            float _3055 = 1.0 - _3317;
            float _3058 = 1.0 - _2952;
            float _3059 = _3055 * _3058;
            float _3061 = 1.0 - _2948;
            float _3062 = _3059 * _3061;
            float _3064 = 1.0 - _2956;
            float _3065 = _3062 * _3064;
            float _3068 = _6485 * _3065;
            _7264 = _3068;
            _7262 = _6484;
        }
        else
        {
            _7264 = 0.0;
            _7262 = vec4(0.0);
        }
        _7263 = _7264;
        _7258 = _7262;
    }
    else
    {
        _7263 = 0.0;
        _7258 = vec4(0.0);
    }
    imageStore(rw_luma_history, _2572, _7258);
    AccumulationPassCommonParams _6708 = AccumulationPassCommonParams(_6725, _6726, _6727, _6728, _6729, _6730, _6731, _2952, _2948, _2956, _2801, _7263, _2935, _6738, _2772);
    bool _6595 = _6708.bIsExistingSample;
    bool _6596 = _6708.bIsNewSample;
    RectificationBox _6983 = RectificationBox(_6973, _6974, _6975, _6976, _6977);
    AccumulationPassData _6761 = AccumulationPassData(_6983, vec3(0.0), 0.0, vec3(0.0), 1.0, 0.0, 0.0);
    RectificationBox _6612 = _6761.clippingBox;
    vec3 _6931 = _6612.boxCenter;
    vec3 _6932 = _6612.boxVec;
    vec3 _6933 = _6612.aabbMin;
    vec3 _6934 = _6612.aabbMax;
    float _6935 = _6612.fBoxCenterWeight;
    vec3 _6613 = _6761.fUpsampledColor;
    float _6614 = _6761.fUpsampledWeight;
    vec3 _6615 = _6761.fHistoryColor;
    float _6616 = _6761.fHistoryWeight;
    float _6617 = _6761.fLock;
    float _6618 = _6761.fLockContributionThisFrame;
    bool _2640;
    if (_6595)
    {
        bool _2638 = !_6596;
        _2640 = _2638;
    }
    else
    {
        _2640 = _6595;
    }
    float _7395;
    float _7396;
    float _7397;
    vec3 _7398;
    float _7399;
    vec3 _7400;
    float _7401;
    vec3 _7402;
    vec3 _7403;
    vec3 _7404;
    vec3 _7405;
    if (_2640)
    {
        RectificationBox _6941 = RectificationBox(_6931, _6932, _6933, _6934, _6935);
        AccumulationPassData _6626 = AccumulationPassData(_6941, _6613, _6614, _6615, _6616, _6617, _6618);
        RectificationBox _6769 = _6626.clippingBox;
        vec3 _6989 = _6769.boxCenter;
        vec3 _6990 = _6769.boxVec;
        vec3 _6991 = _6769.aabbMin;
        vec3 _6992 = _6769.aabbMax;
        float _6993 = _6769.fBoxCenterWeight;
        vec3 _6770 = _6626.fUpsampledColor;
        float _6771 = _6626.fUpsampledWeight;
        float _6773 = _6626.fHistoryWeight;
        float _6775 = _6626.fLockContributionThisFrame;
        vec2 _3329 = _6708.fReprojectedHrUv;
        vec2 _3332 = _2999.zw;
        vec4 _3334 = cbNvnDims.fU5;
        vec2 _3335 = _3334.xy;
        vec2 _3367 = _3329 * _3332;
        vec2 _3369 = _3332 - vec2(0.5);
        vec2 _3379 = min(_3367, _3369);
        vec2 _3384 = max(vec2(0.5), _3379);
        vec2 _3374 = _3384 * _3335;
        vec4 _3389 = textureLod(r_internal_upscaled_color, _3374, 0.0);
        vec3 _3339 = _3389.xyz;
        vec3 _3344 = _3339 * 1.0;
        vec3 _3349 = _3344 * 1.0;
        float _3399 = _3349.x;
        float _3400 = 0.25 * _3399;
        float _3402 = _3349.y;
        float _3403 = 0.5 * _3402;
        float _3404 = _3400 + _3403;
        float _3406 = _3349.z;
        float _3407 = 0.25 * _3406;
        float _3408 = _3404 + _3407;
        float _3411 = 0.5 * _3399;
        float _3414 = 0.5 * _3406;
        float _3415 = _3411 - _3414;
        float _3418 = (-0.25) * _3399;
        float _3422 = _3418 + _3403;
        float _3426 = _3422 - _3407;
        vec3 _3427 = vec3(_3408, _3415, _3426);
        float _3356 = _3389.w;
        RectificationBox _6999 = RectificationBox(_6989, _6990, _6991, _6992, _6993);
        AccumulationPassData _6783 = AccumulationPassData(_6999, _6770, _6771, _3427, _6773, _3356, _6775);
        RectificationBox _6627 = _6783.clippingBox;
        vec3 _6942 = _6627.boxCenter;
        vec3 _6943 = _6627.boxVec;
        vec3 _6944 = _6627.aabbMin;
        vec3 _6945 = _6627.aabbMax;
        float _6946 = _6627.fBoxCenterWeight;
        vec3 _6628 = _6783.fUpsampledColor;
        float _6629 = _6783.fUpsampledWeight;
        vec3 _6630 = _6783.fHistoryColor;
        float _6631 = _6783.fHistoryWeight;
        float _6632 = _6783.fLock;
        float _6633 = _6783.fLockContributionThisFrame;
        _7405 = _6942;
        _7404 = _6943;
        _7403 = _6944;
        _7402 = _6945;
        _7401 = _6946;
        _7400 = _6628;
        _7399 = _6629;
        _7398 = _6630;
        _7397 = _6631;
        _7396 = _6632;
        _7395 = _6633;
    }
    else
    {
        _7405 = _6931;
        _7404 = _6932;
        _7403 = _6933;
        _7402 = _6934;
        _7401 = _6935;
        _7400 = _6613;
        _7399 = _6614;
        _7398 = _6615;
        _7397 = _6616;
        _7396 = _6617;
        _7395 = _6618;
    }
    ivec2 _6793 = _6708.iPxHrPos;
    vec2 _6794 = _6708.fHrUv;
    vec2 _6795 = _6708.fMotionVector;
    float _6796 = _6708.fDisocclusion;
    float _6797 = _6708.fReactiveMask;
    float _6798 = _6708.fShadingChange;
    AccumulationPassData _6641 = AccumulationPassData(RectificationBox(_7405, _7404, _7403, _7402, _7401), _7400, _7399, _7398, _7397, _7396, _7395);
    RectificationBox _6807 = _6641.clippingBox;
    vec3 _7005 = _6807.boxCenter;
    vec3 _7006 = _6807.boxVec;
    vec3 _7007 = _6807.aabbMin;
    vec3 _7008 = _6807.aabbMax;
    float _7009 = _6807.fBoxCenterWeight;
    vec3 _6808 = _6641.fUpsampledColor;
    float _6809 = _6641.fUpsampledWeight;
    vec3 _6810 = _6641.fHistoryColor;
    float _6811 = _6641.fHistoryWeight;
    float _6812 = _6641.fLock;
    bool _3455 = _6596 == false;
    float _3456 = float(_3455);
    float _3459 = _6812 * _3456;
    float _3529 = clamp(_6798, 0.0, 1.0);
    float _3534 = max(_6797, _6796);
    float _3539 = max(_3529, _3534);
    float _3473 = _3539 * 2.0;
    float _3474 = _3459 - _3473;
    float _3544 = max(0.0, _3474);
    float _3479 = _3544 - 1.0;
    float _3548 = clamp(_3479, 0.0, 1.0);
    float _3481 = _3548 * 1.0;
    float _3552 = clamp(_3481, 0.0, 1.0);
    float _3558 = imageLoad(rw_new_locks, _6793).x;
    float _3489 = _6798 * 0.0;
    float _3563 = max(_3489, _6797);
    float _3493 = 1.0 - _3563;
    float _3494 = _3558 * _3493;
    float _3498 = _3544 + _3494;
    float _3568 = min(_3498, 2.0);
    float _3573 = max(0.0, _3568);
    float _3503 = cbNvnDims.fU5.z;
    float _3505 = 1.0 - _3539;
    float _3506 = _3503 * _3505;
    float _3510 = _3573 - _3506;
    float _3578 = max(0.0, _3510);
    vec2 _3517 = _6794 - _6795;
    float _3582 = _3517.x;
    bool _3583 = _3582 >= 0.0;
    bool _3589;
    if (_3583)
    {
        bool _3587 = _3582 <= 1.0;
        _3589 = _3587;
    }
    else
    {
        _3589 = _3583;
    }
    bool _3601;
    if (_3589)
    {
        float _3592 = _3517.y;
        bool _3593 = _3592 >= 0.0;
        bool _3599;
        if (_3593)
        {
            bool _3597 = _3592 <= 1.0;
            _3599 = _3597;
        }
        else
        {
            _3599 = _3593;
        }
        _3601 = _3599;
    }
    else
    {
        _3601 = _3589;
    }
    bool _3520 = _3601 == true;
    float _3521 = float(_3520);
    float _3524 = _3578 * _3521;
    RectificationBox _7015 = RectificationBox(_7005, _7006, _7007, _7008, _7009);
    AccumulationPassData _6821 = AccumulationPassData(_7015, _6808, _6809, _6810, _6811, _3524, _3552);
    RectificationBox _6829 = _6821.clippingBox;
    vec3 _7021 = _6829.boxCenter;
    vec3 _7022 = _6829.boxVec;
    vec3 _7023 = _6829.aabbMin;
    vec3 _7024 = _6829.aabbMax;
    float _7025 = _6829.fBoxCenterWeight;
    vec3 _6830 = _6821.fUpsampledColor;
    float _6831 = _6821.fUpsampledWeight;
    vec3 _6832 = _6821.fHistoryColor;
    float _6834 = _6821.fLock;
    float _6835 = _6821.fLockContributionThisFrame;
    float _3612 = _6708.fAccumulation;
    float _3613 = _6708.f4KVelocity;
    float _3615 = _3613 * 1.0;
    float _3616 = _3615 / 0.5;
    float _3631 = max(0.0, _3616);
    float _3635 = clamp(_3631, 0.0, 1.0);
    float _3641 = mix(_3612, 0.1500000059604644775390625, _3635);
    float _3646 = min(_3612, _3641);
    RectificationBox _7031 = RectificationBox(_7021, _7022, _7023, _7024, _7025);
    AccumulationPassData _6843 = AccumulationPassData(_7031, _6830, _6831, _6832, _3646, _6834, _6835);
    vec2 _3861 = vec2(_6793);
    vec2 _3862 = _3861 + vec2(0.5);
    vec2 _4356 = cbFSR3Upscaler.fDownscaleFactor;
    vec2 _3865 = _3862 * _4356;
    vec2 _3867 = floor(_3865);
    ivec2 _3868 = ivec2(_3867);
    vec2 _3870 = vec2(_3868);
    vec2 _3871 = _3870 + vec2(0.5);
    vec2 _4360 = cbFSR3Upscaler.fJitter;
    vec2 _3873 = _3871 - _4360;
    float _3892 = _3873.y;
    float _3894 = _3865.y;
    bool _3895 = _3892 > _3894;
    float _3897 = _3873.x;
    float _3899 = _3865.x;
    bool _3900 = _3897 > _3899;
    bool _3904 = _3612 == 0.0;
    ivec2 _3912 = _3868.xx;
    bvec2 _3914 = bvec2(_3900);
    ivec2 _3915 = mix(ivec2(-1, 0), ivec2(1, 0), _3914);
    ivec2 _3916 = _3912 + _3915;
    ivec2 _3921 = mix(ivec2(1, 2), ivec2(-1, -2), _3914);
    ivec2 _3922 = _3912 + _3921;
    ivec2 _3924 = _3868.yy;
    bvec2 _3926 = bvec2(_3895);
    ivec2 _3927 = mix(ivec2(-1, 0), ivec2(1, 0), _3926);
    ivec2 _3928 = _3924 + _3927;
    ivec2 _3933 = mix(ivec2(1, 2), ivec2(-1, -2), _3926);
    ivec2 _3934 = _3924 + _3933;
    ivec2 _4364 = cbFSR3Upscaler.iRenderSize;
    ivec2 _3936 = _4364 - ivec2(1);
    int _3938 = _3916.x;
    int _3940 = _3936.x;
    int _3941 = clamp(_3938, 0, _3940);
    int _3943 = _3916.y;
    int _3946 = clamp(_3943, 0, _3940);
    ivec2 _3947 = ivec2(_3941, _3946);
    int _3949 = _3922.x;
    int _3952 = clamp(_3949, 0, _3940);
    ivec2 _3958 = ivec2(_3952, _7795);
    int _3960 = _3928.x;
    int _3962 = _3936.y;
    int _3963 = clamp(_3960, 0, _3962);
    int _3965 = _3928.y;
    int _3968 = clamp(_3965, 0, _3962);
    ivec2 _3969 = ivec2(_3963, _3968);
    int _3971 = _3934.x;
    int _3974 = clamp(_3971, 0, _3962);
    ivec2 _3980 = ivec2(_3974, _7795);
    int _3982 = _3947.x;
    int _3984 = _3969.x;
    ivec2 _3985 = ivec2(_3982, _3984);
    int _3987 = _3958.x;
    ivec2 _3990 = ivec2(_3987, _3984);
    vec4 _4403 = texelFetch(r_input_color_jittered, _3985, 0);
    vec3 _4404 = _4403.xyz;
    vec4 _4410 = texelFetch(r_input_color_jittered, _3990, 0);
    vec3 _4411 = _4410.xyz;
    float _4375 = _4404.x;
    float _4377 = _4411.x;
    vec2 _4378 = vec2(_4375, _4377);
    float _4380 = _4404.y;
    float _4382 = _4411.y;
    vec2 _4383 = vec2(_4380, _4382);
    float _4385 = _4404.z;
    float _4387 = _4411.z;
    vec2 _4388 = vec2(_4385, _4387);
    vec2 _4391 = _4378 * 1.0;
    vec2 _4394 = _4383 * 1.0;
    vec2 _4397 = _4388 * 1.0;
    int _3998 = _3980.x;
    ivec2 _3999 = ivec2(_3982, _3998);
    ivec2 _4004 = ivec2(_3987, _3998);
    vec4 _4459 = texelFetch(r_input_color_jittered, _3999, 0);
    vec3 _4460 = _4459.xyz;
    vec4 _4466 = texelFetch(r_input_color_jittered, _4004, 0);
    vec3 _4467 = _4466.xyz;
    float _4431 = _4460.x;
    float _4433 = _4467.x;
    vec2 _4434 = vec2(_4431, _4433);
    float _4436 = _4460.y;
    float _4438 = _4467.y;
    vec2 _4439 = vec2(_4436, _4438);
    float _4441 = _4460.z;
    float _4443 = _4467.z;
    vec2 _4444 = vec2(_4441, _4443);
    vec2 _4447 = _4434 * 1.0;
    vec2 _4450 = _4439 * 1.0;
    vec2 _4453 = _4444 * 1.0;
    int _4012 = _3969.y;
    ivec2 _4013 = ivec2(_3982, _4012);
    ivec2 _4018 = ivec2(_3987, _4012);
    vec4 _4515 = texelFetch(r_input_color_jittered, _4013, 0);
    vec3 _4516 = _4515.xyz;
    vec4 _4522 = texelFetch(r_input_color_jittered, _4018, 0);
    vec3 _4523 = _4522.xyz;
    float _4487 = _4516.x;
    float _4489 = _4523.x;
    vec2 _4490 = vec2(_4487, _4489);
    float _4492 = _4516.y;
    float _4494 = _4523.y;
    vec2 _4495 = vec2(_4492, _4494);
    float _4497 = _4516.z;
    float _4499 = _4523.z;
    vec2 _4500 = vec2(_4497, _4499);
    vec2 _4503 = _4490 * 1.0;
    vec2 _4506 = _4495 * 1.0;
    vec2 _4509 = _4500 * 1.0;
    int _4024 = _3947.y;
    ivec2 _4027 = ivec2(_4024, _3984);
    ivec2 _4032 = ivec2(_4024, _3998);
    vec4 _4571 = texelFetch(r_input_color_jittered, _4027, 0);
    vec3 _4572 = _4571.xyz;
    vec4 _4578 = texelFetch(r_input_color_jittered, _4032, 0);
    vec3 _4579 = _4578.xyz;
    float _4543 = _4572.x;
    float _4545 = _4579.x;
    vec2 _4546 = vec2(_4543, _4545);
    float _4548 = _4572.y;
    float _4550 = _4579.y;
    vec2 _4551 = vec2(_4548, _4550);
    float _4553 = _4572.z;
    float _4555 = _4579.z;
    vec2 _4556 = vec2(_4553, _4555);
    vec2 _4559 = _4546 * 1.0;
    vec2 _4562 = _4551 * 1.0;
    vec2 _4565 = _4556 * 1.0;
    ivec2 _4041 = ivec2(_4024, _4012);
    vec4 _4627 = texelFetch(r_input_color_jittered, _4041, 0);
    vec3 _4628 = _4627.xyz;
    vec4 _4634 = texelFetch(r_input_color_jittered, _4041, 0);
    vec3 _4635 = _4634.xyz;
    float _4599 = _4628.x;
    float _4601 = _4635.x;
    vec2 _4602 = vec2(_4599, _4601);
    float _4604 = _4628.y;
    float _4606 = _4635.y;
    vec2 _4607 = vec2(_4604, _4606);
    float _4609 = _4628.z;
    float _4611 = _4635.z;
    vec2 _4612 = vec2(_4609, _4611);
    vec2 _4615 = _4602 * 1.0;
    vec2 _4618 = _4607 * 1.0;
    vec2 _4621 = _4612 * 1.0;
    vec2 _4651 = _4391 + _4397;
    vec2 _4652 = _4651 * 0.25;
    vec2 _4656 = _4394 * 0.5;
    vec2 _4658 = _4656 + _4652;
    vec2 _4660 = _4652 * 2.0;
    vec2 _4662 = _4660 - _4397;
    vec2 _4666 = _4656 - _4652;
    vec2 _4673 = _4447 + _4453;
    vec2 _4674 = _4673 * 0.25;
    vec2 _4678 = _4450 * 0.5;
    vec2 _4680 = _4678 + _4674;
    vec2 _4682 = _4674 * 2.0;
    vec2 _4684 = _4682 - _4453;
    vec2 _4688 = _4678 - _4674;
    vec2 _4695 = _4503 + _4509;
    vec2 _4696 = _4695 * 0.25;
    vec2 _4700 = _4506 * 0.5;
    vec2 _4702 = _4700 + _4696;
    vec2 _4704 = _4696 * 2.0;
    vec2 _4706 = _4704 - _4509;
    vec2 _4710 = _4700 - _4696;
    vec2 _4717 = _4559 + _4565;
    vec2 _4718 = _4717 * 0.25;
    vec2 _4722 = _4562 * 0.5;
    vec2 _4724 = _4722 + _4718;
    vec2 _4726 = _4718 * 2.0;
    vec2 _4728 = _4726 - _4565;
    vec2 _4732 = _4722 - _4718;
    vec2 _4739 = _4615 + _4621;
    vec2 _4740 = _4739 * 0.25;
    vec2 _4744 = _4618 * 0.5;
    vec2 _4746 = _4744 + _4740;
    vec2 _4748 = _4740 * 2.0;
    vec2 _4750 = _4748 - _4621;
    vec2 _4754 = _4744 - _4740;
    vec2 _4762 = vec2(1.0) / _4356;
    vec2 _4764 = _4762 - vec2(1.0);
    float _4765 = _4764.x;
    float _4766 = 1.0 + _4765;
    float _4777 = min(1.9900000095367431640625, _4766);
    vec3 _6860 = _6843.fUpsampledColor;
    float _6861 = _6843.fUpsampledWeight;
    vec3 _6862 = _6843.fHistoryColor;
    float _6863 = _6843.fHistoryWeight;
    float _6864 = _6843.fLock;
    float _6865 = _6843.fLockContributionThisFrame;
    float _4090 = 1.0 + _4777;
    float _4091 = _4090 * 0.300000011920928955078125;
    float _4782 = max(1.0, _4091);
    float _4094 = _6796 * 0.5;
    float _4095 = 1.0 - _4094;
    float _4097 = 1.0 - _6798;
    float _4100 = _6863 * 5.0;
    float _4786 = clamp(_4100, 0.0, 1.0);
    float _4791 = min(_4097, _4786);
    float _4796 = min(_4095, _4791);
    float _4802 = mix(_4782, _4777, _4796);
    PairedRectificationBoxAndAccumulatedColorAndWeight _5976 = PairedRectificationBoxAndAccumulatedColorAndWeight(_7245, _7245, _7245, _7245, _7245, _7245, _7245, _7245, _7245, _7245, _7245, _7244, _7244);
    vec2 _6030 = _5976.boxCenterR;
    vec2 _6031 = _5976.boxCenterG;
    vec2 _6032 = _5976.boxCenterB;
    vec2 _6033 = _5976.boxVecR;
    vec2 _6034 = _5976.boxVecG;
    vec2 _6035 = _5976.boxVecB;
    vec2 _6036 = _5976.fBoxCenterWeight;
    vec2 _6037 = _5976.fColorR;
    vec2 _6038 = _5976.fColorG;
    vec2 _6039 = _5976.fColorB;
    vec2 _6040 = _5976.fWeight;
    float _4806 = _4802 * _4802;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6056 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6030, _6031, _6032, _6033, _6034, _6035, _6036, _6037, _6038, _6039, _6040, _4806, -2.2999999523162841796875);
    float _4131 = cbNvnDims.fNativeBoxW[0].x;
    float _4813 = float(true);
    vec2 _4816 = vec2(_4813, _7796);
    vec2 _6077 = _6056.fColorR;
    vec2 _6078 = _6056.fColorG;
    vec2 _6079 = _6056.fColorB;
    vec2 _6080 = _6056.fWeight;
    float _6081 = _6056.fKernelBiasSq;
    float _6082 = _6056.fRectificationCurveBias;
    float _4134 = _4816.x;
    float _4821 = _4131 * _4134;
    vec2 _4822 = vec2(_4821, 0.0);
    vec2 _4825 = _4746 * _4822;
    vec2 _4829 = _4750 * _4822;
    vec2 _4833 = _4754 * _4822;
    vec2 _4838 = _4746 * _4825;
    vec2 _4843 = _4750 * _4829;
    vec2 _4848 = _4754 * _4833;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6096 = PairedRectificationBoxAndAccumulatedColorAndWeight(_4825, _4829, _4833, _4838, _4843, _4848, _4822, _6077, _6078, _6079, _6080, _6081, _6082);
    vec4 _4141 = cbNvnDims.fNativeBoxW[0];
    vec2 _4142 = _4141.yz;
    vec2 _4858 = vec2(_4813);
    vec2 _6110 = _6096.boxCenterR;
    vec2 _6111 = _6096.boxCenterG;
    vec2 _6112 = _6096.boxCenterB;
    vec2 _6113 = _6096.boxVecR;
    vec2 _6114 = _6096.boxVecG;
    vec2 _6115 = _6096.boxVecB;
    vec2 _6116 = _6096.fBoxCenterWeight;
    vec2 _6117 = _6096.fColorR;
    vec2 _6118 = _6096.fColorG;
    vec2 _6119 = _6096.fColorB;
    vec2 _6120 = _6096.fWeight;
    float _6121 = _6096.fKernelBiasSq;
    float _6122 = _6096.fRectificationCurveBias;
    vec2 _4866 = _4142 * _4858;
    vec2 _4869 = _4658 * _4866;
    vec2 _4872 = _4662 * _4866;
    vec2 _4875 = _4666 * _4866;
    vec2 _4879 = _6110 + _4869;
    vec2 _4884 = _6111 + _4872;
    vec2 _4889 = _6112 + _4875;
    vec2 _4893 = _4658 * _4869;
    vec2 _4896 = _6113 + _4893;
    vec2 _4900 = _4662 * _4872;
    vec2 _4903 = _6114 + _4900;
    vec2 _4907 = _4666 * _4875;
    vec2 _4910 = _6115 + _4907;
    vec2 _4915 = _6116 + _4866;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6136 = PairedRectificationBoxAndAccumulatedColorAndWeight(_4879, _4884, _4889, _4896, _4903, _4910, _4915, _6117, _6118, _6119, _6120, _6121, _6122);
    float _4151 = cbNvnDims.fNativeBoxW[0].w;
    float _4153 = cbNvnDims.fNativeBoxW[1].x;
    vec2 _4154 = vec2(_4151, _4153);
    vec2 _6150 = _6136.boxCenterR;
    vec2 _6151 = _6136.boxCenterG;
    vec2 _6152 = _6136.boxCenterB;
    vec2 _6153 = _6136.boxVecR;
    vec2 _6154 = _6136.boxVecG;
    vec2 _6155 = _6136.boxVecB;
    vec2 _6156 = _6136.fBoxCenterWeight;
    vec2 _6157 = _6136.fColorR;
    vec2 _6158 = _6136.fColorG;
    vec2 _6159 = _6136.fColorB;
    vec2 _6160 = _6136.fWeight;
    float _6161 = _6136.fKernelBiasSq;
    float _6162 = _6136.fRectificationCurveBias;
    vec2 _4931 = _4154 * _4858;
    vec2 _4934 = _4680 * _4931;
    vec2 _4937 = _4684 * _4931;
    vec2 _4940 = _4688 * _4931;
    vec2 _4944 = _6150 + _4934;
    vec2 _4949 = _6151 + _4937;
    vec2 _4954 = _6152 + _4940;
    vec2 _4958 = _4680 * _4934;
    vec2 _4961 = _6153 + _4958;
    vec2 _4965 = _4684 * _4937;
    vec2 _4968 = _6154 + _4965;
    vec2 _4972 = _4688 * _4940;
    vec2 _4975 = _6155 + _4972;
    vec2 _4980 = _6156 + _4931;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6176 = PairedRectificationBoxAndAccumulatedColorAndWeight(_4944, _4949, _4954, _4961, _4968, _4975, _4980, _6157, _6158, _6159, _6160, _6161, _6162);
    vec4 _4163 = cbNvnDims.fNativeBoxW[1];
    vec2 _4164 = _4163.yz;
    vec2 _6190 = _6176.boxCenterR;
    vec2 _6191 = _6176.boxCenterG;
    vec2 _6192 = _6176.boxCenterB;
    vec2 _6193 = _6176.boxVecR;
    vec2 _6194 = _6176.boxVecG;
    vec2 _6195 = _6176.boxVecB;
    vec2 _6196 = _6176.fBoxCenterWeight;
    vec2 _6197 = _6176.fColorR;
    vec2 _6198 = _6176.fColorG;
    vec2 _6199 = _6176.fColorB;
    vec2 _6200 = _6176.fWeight;
    float _6201 = _6176.fKernelBiasSq;
    float _6202 = _6176.fRectificationCurveBias;
    vec2 _4996 = _4164 * _4858;
    vec2 _4999 = _4702 * _4996;
    vec2 _5002 = _4706 * _4996;
    vec2 _5005 = _4710 * _4996;
    vec2 _5009 = _6190 + _4999;
    vec2 _5014 = _6191 + _5002;
    vec2 _5019 = _6192 + _5005;
    vec2 _5023 = _4702 * _4999;
    vec2 _5026 = _6193 + _5023;
    vec2 _5030 = _4706 * _5002;
    vec2 _5033 = _6194 + _5030;
    vec2 _5037 = _4710 * _5005;
    vec2 _5040 = _6195 + _5037;
    vec2 _5045 = _6196 + _4996;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6216 = PairedRectificationBoxAndAccumulatedColorAndWeight(_5009, _5014, _5019, _5026, _5033, _5040, _5045, _6197, _6198, _6199, _6200, _6201, _6202);
    float _4173 = cbNvnDims.fNativeBoxW[1].w;
    float _4175 = cbNvnDims.fNativeBoxW[2].x;
    vec2 _4176 = vec2(_4173, _4175);
    vec2 _6230 = _6216.boxCenterR;
    vec2 _6231 = _6216.boxCenterG;
    vec2 _6232 = _6216.boxCenterB;
    vec2 _6233 = _6216.boxVecR;
    vec2 _6234 = _6216.boxVecG;
    vec2 _6235 = _6216.boxVecB;
    vec2 _6236 = _6216.fBoxCenterWeight;
    vec2 _6237 = _6216.fColorR;
    vec2 _6238 = _6216.fColorG;
    vec2 _6239 = _6216.fColorB;
    vec2 _6240 = _6216.fWeight;
    float _6241 = _6216.fKernelBiasSq;
    float _6242 = _6216.fRectificationCurveBias;
    vec2 _5061 = _4176 * _4858;
    vec2 _5064 = _4724 * _5061;
    vec2 _5067 = _4728 * _5061;
    vec2 _5070 = _4732 * _5061;
    vec2 _5074 = _6230 + _5064;
    vec2 _5079 = _6231 + _5067;
    vec2 _5084 = _6232 + _5070;
    vec2 _5088 = _4724 * _5064;
    vec2 _5091 = _6233 + _5088;
    vec2 _5095 = _4728 * _5067;
    vec2 _5098 = _6234 + _5095;
    vec2 _5102 = _4732 * _5070;
    vec2 _5105 = _6235 + _5102;
    vec2 _5110 = _6236 + _5061;
    PairedRectificationBoxAndAccumulatedColorAndWeight _6256 = PairedRectificationBoxAndAccumulatedColorAndWeight(_5074, _5079, _5084, _5091, _5098, _5105, _5110, _6237, _6238, _6239, _6240, _6241, _6242);
    vec2 _5977 = _6256.boxCenterR;
    vec2 _5978 = _6256.boxCenterG;
    vec2 _5979 = _6256.boxCenterB;
    vec2 _5980 = _6256.boxVecR;
    vec2 _5981 = _6256.boxVecG;
    vec2 _5982 = _6256.boxVecB;
    vec2 _5983 = _6256.fBoxCenterWeight;
    vec2 _5984 = _6256.fColorR;
    vec2 _5985 = _6256.fColorG;
    vec2 _5986 = _6256.fColorB;
    vec2 _5987 = _6256.fWeight;
    float _5988 = _6256.fKernelBiasSq;
    float _5989 = _6256.fRectificationCurveBias;
    float _5113 = _6256.boxCenterR.x;
    float _5114 = _6256.boxCenterR.y;
    float _5115 = _5113 + _5114;
    float _5116 = _6256.boxVecR.x;
    float _5117 = _6256.boxVecR.y;
    float _5118 = _5116 + _5117;
    vec2 _5119 = vec2(_5115, _5118);
    float _5120 = _6256.boxCenterG.x;
    float _5121 = _6256.boxCenterG.y;
    float _5122 = _5120 + _5121;
    float _5123 = _6256.boxVecG.x;
    float _5124 = _6256.boxVecG.y;
    float _5125 = _5123 + _5124;
    vec2 _5126 = vec2(_5122, _5125);
    float _5127 = _6256.boxCenterB.x;
    float _5128 = _6256.boxCenterB.y;
    float _5129 = _5127 + _5128;
    float _5130 = _6256.boxVecB.x;
    float _5131 = _6256.boxVecB.y;
    float _5132 = _5130 + _5131;
    vec2 _5133 = vec2(_5129, _5132);
    float _5134 = _6256.fBoxCenterWeight.x;
    float _5135 = _6256.fBoxCenterWeight.y;
    float _5136 = _5134 + _5135;
    bool _4191 = !_3904;
    float _7652;
    vec3 _7654;
    if (_4191)
    {
        float _4194 = cbNvnDims.fNativeLanczosW[0].x;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6003 = PairedRectificationBoxAndAccumulatedColorAndWeight(_5977, _5978, _5979, _5980, _5981, _5982, _5983, _5984, _5985, _5986, _5987, _5988, _5989);
        vec2 _6270 = _6003.boxCenterR;
        vec2 _6271 = _6003.boxCenterG;
        vec2 _6272 = _6003.boxCenterB;
        vec2 _6273 = _6003.boxVecR;
        vec2 _6274 = _6003.boxVecG;
        vec2 _6275 = _6003.boxVecB;
        vec2 _6276 = _6003.fBoxCenterWeight;
        float _6281 = _6003.fKernelBiasSq;
        float _6282 = _6003.fRectificationCurveBias;
        float _5148 = _4134 * _4194;
        vec2 _5149 = vec2(_5148, 0.0);
        vec2 _5152 = _4746 * _5149;
        vec2 _5156 = _4750 * _5149;
        vec2 _5160 = _4754 * _5149;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6296 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6270, _6271, _6272, _6273, _6274, _6275, _6276, _5152, _5156, _5160, _5149, _6281, _6282);
        vec4 _4204 = cbNvnDims.fNativeLanczosW[0];
        vec2 _4205 = _4204.yz;
        vec2 _6310 = _6296.boxCenterR;
        vec2 _6311 = _6296.boxCenterG;
        vec2 _6312 = _6296.boxCenterB;
        vec2 _6313 = _6296.boxVecR;
        vec2 _6314 = _6296.boxVecG;
        vec2 _6315 = _6296.boxVecB;
        vec2 _6316 = _6296.fBoxCenterWeight;
        vec2 _6317 = _6296.fColorR;
        vec2 _6318 = _6296.fColorG;
        vec2 _6319 = _6296.fColorB;
        vec2 _6320 = _6296.fWeight;
        float _6321 = _6296.fKernelBiasSq;
        float _6322 = _6296.fRectificationCurveBias;
        vec2 _5175 = _4858 * _4205;
        vec2 _5178 = _4658 * _5175;
        vec2 _5181 = _6317 + _5178;
        vec2 _5185 = _4662 * _5175;
        vec2 _5188 = _6318 + _5185;
        vec2 _5192 = _4666 * _5175;
        vec2 _5195 = _6319 + _5192;
        vec2 _5200 = _6320 + _5175;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6336 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6310, _6311, _6312, _6313, _6314, _6315, _6316, _5181, _5188, _5195, _5200, _6321, _6322);
        float _4214 = cbNvnDims.fNativeLanczosW[0].w;
        float _4216 = cbNvnDims.fNativeLanczosW[1].x;
        vec2 _4217 = vec2(_4214, _4216);
        vec2 _6350 = _6336.boxCenterR;
        vec2 _6351 = _6336.boxCenterG;
        vec2 _6352 = _6336.boxCenterB;
        vec2 _6353 = _6336.boxVecR;
        vec2 _6354 = _6336.boxVecG;
        vec2 _6355 = _6336.boxVecB;
        vec2 _6356 = _6336.fBoxCenterWeight;
        vec2 _6357 = _6336.fColorR;
        vec2 _6358 = _6336.fColorG;
        vec2 _6359 = _6336.fColorB;
        vec2 _6360 = _6336.fWeight;
        float _6361 = _6336.fKernelBiasSq;
        float _6362 = _6336.fRectificationCurveBias;
        vec2 _5213 = _4858 * _4217;
        vec2 _5216 = _4680 * _5213;
        vec2 _5219 = _6357 + _5216;
        vec2 _5223 = _4684 * _5213;
        vec2 _5226 = _6358 + _5223;
        vec2 _5230 = _4688 * _5213;
        vec2 _5233 = _6359 + _5230;
        vec2 _5238 = _6360 + _5213;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6376 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6350, _6351, _6352, _6353, _6354, _6355, _6356, _5219, _5226, _5233, _5238, _6361, _6362);
        vec4 _4226 = cbNvnDims.fNativeLanczosW[1];
        vec2 _4227 = _4226.yz;
        vec2 _6390 = _6376.boxCenterR;
        vec2 _6391 = _6376.boxCenterG;
        vec2 _6392 = _6376.boxCenterB;
        vec2 _6393 = _6376.boxVecR;
        vec2 _6394 = _6376.boxVecG;
        vec2 _6395 = _6376.boxVecB;
        vec2 _6396 = _6376.fBoxCenterWeight;
        vec2 _6397 = _6376.fColorR;
        vec2 _6398 = _6376.fColorG;
        vec2 _6399 = _6376.fColorB;
        vec2 _6400 = _6376.fWeight;
        float _6401 = _6376.fKernelBiasSq;
        float _6402 = _6376.fRectificationCurveBias;
        vec2 _5251 = _4858 * _4227;
        vec2 _5254 = _4702 * _5251;
        vec2 _5257 = _6397 + _5254;
        vec2 _5261 = _4706 * _5251;
        vec2 _5264 = _6398 + _5261;
        vec2 _5268 = _4710 * _5251;
        vec2 _5271 = _6399 + _5268;
        vec2 _5276 = _6400 + _5251;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6416 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6390, _6391, _6392, _6393, _6394, _6395, _6396, _5257, _5264, _5271, _5276, _6401, _6402);
        float _4236 = cbNvnDims.fNativeLanczosW[1].w;
        float _4238 = cbNvnDims.fNativeLanczosW[2].x;
        vec2 _4239 = vec2(_4236, _4238);
        vec2 _6430 = _6416.boxCenterR;
        vec2 _6431 = _6416.boxCenterG;
        vec2 _6432 = _6416.boxCenterB;
        vec2 _6433 = _6416.boxVecR;
        vec2 _6434 = _6416.boxVecG;
        vec2 _6435 = _6416.boxVecB;
        vec2 _6436 = _6416.fBoxCenterWeight;
        vec2 _6437 = _6416.fColorR;
        vec2 _6438 = _6416.fColorG;
        vec2 _6439 = _6416.fColorB;
        vec2 _6440 = _6416.fWeight;
        float _6441 = _6416.fKernelBiasSq;
        float _6442 = _6416.fRectificationCurveBias;
        vec2 _5289 = _4858 * _4239;
        vec2 _5292 = _4724 * _5289;
        vec2 _5295 = _6437 + _5292;
        vec2 _5299 = _4728 * _5289;
        vec2 _5302 = _6438 + _5299;
        vec2 _5306 = _4732 * _5289;
        vec2 _5309 = _6439 + _5306;
        vec2 _5314 = _6440 + _5289;
        PairedRectificationBoxAndAccumulatedColorAndWeight _6456 = PairedRectificationBoxAndAccumulatedColorAndWeight(_6430, _6431, _6432, _6433, _6434, _6435, _6436, _5295, _5302, _5309, _5314, _6441, _6442);
        float _5317 = _6456.fColorR.x;
        float _5318 = _6456.fColorR.y;
        float _5319 = _5317 + _5318;
        vec4 _7197;
        _7197.x = _5319;
        float _5321 = _6456.fColorG.x;
        float _5322 = _6456.fColorG.y;
        float _5323 = _5321 + _5322;
        _7197.y = _5323;
        float _5325 = _6456.fColorB.x;
        float _5326 = _6456.fColorB.y;
        float _5327 = _5325 + _5326;
        _7197.z = _5327;
        float _5329 = _6456.fWeight.x;
        float _5330 = _6456.fWeight.y;
        float _5331 = _5329 + _5330;
        _7197.w = _5331;
        vec3 _4251 = _7197.xyz;
        float _4254 = _7197.w;
        _7654 = _4251;
        _7652 = _4254;
    }
    else
    {
        _7654 = _6860;
        _7652 = _6861;
    }
    vec2 _5388 = min(_4658, _4680);
    vec2 _5393 = min(_4702, _4724);
    vec2 _5398 = min(_5388, _5393);
    vec2 _5403 = max(_4658, _4680);
    vec2 _5408 = max(_4702, _4724);
    vec2 _5413 = max(_5403, _5408);
    float _5370 = _5398.x;
    float _5372 = _5398.y;
    float _5374 = _4746.x;
    float _5419 = min(_5372, _5374);
    float _5420 = min(_5370, _5419);
    float _5377 = _5413.x;
    float _5379 = _5413.y;
    float _5426 = max(_5379, _5374);
    float _5427 = max(_5377, _5426);
    vec2 _5383 = vec2(_5420, _5427);
    vec2 _5483 = min(_4662, _4684);
    vec2 _5488 = min(_4706, _4728);
    vec2 _5493 = min(_5483, _5488);
    vec2 _5498 = max(_4662, _4684);
    vec2 _5503 = max(_4706, _4728);
    vec2 _5508 = max(_5498, _5503);
    float _5465 = _5493.x;
    float _5467 = _5493.y;
    float _5469 = _4750.x;
    float _5514 = min(_5467, _5469);
    float _5515 = min(_5465, _5514);
    float _5472 = _5508.x;
    float _5474 = _5508.y;
    float _5521 = max(_5474, _5469);
    float _5522 = max(_5472, _5521);
    vec2 _5478 = vec2(_5515, _5522);
    vec2 _5578 = min(_4666, _4688);
    vec2 _5583 = min(_4710, _4732);
    vec2 _5588 = min(_5578, _5583);
    vec2 _5593 = max(_4666, _4688);
    vec2 _5598 = max(_4710, _4732);
    vec2 _5603 = max(_5593, _5598);
    float _5560 = _5588.x;
    float _5562 = _5588.y;
    float _5564 = _4754.x;
    float _5609 = min(_5562, _5564);
    float _5610 = min(_5560, _5609);
    float _5567 = _5603.x;
    float _5569 = _5603.y;
    float _5616 = max(_5569, _5564);
    float _5617 = max(_5567, _5616);
    vec2 _5573 = vec2(_5610, _5617);
    float _4276 = _5119.x;
    float _4278 = _5126.x;
    float _4280 = _5133.x;
    vec3 _4281 = vec3(_4276, _4278, _4280);
    float _4284 = _5119.y;
    float _4286 = _5126.y;
    float _4288 = _5133.y;
    vec3 _4289 = vec3(_4284, _4286, _4288);
    float _4292 = _5383.x;
    float _4294 = _5478.x;
    float _4296 = _5573.x;
    vec3 _4297 = vec3(_4292, _4294, _4296);
    float _4300 = _5383.y;
    float _4302 = _5478.y;
    float _4304 = _5573.y;
    vec3 _4305 = vec3(_4300, _4302, _4304);
    RectificationBox _7042 = RectificationBox(_4281, _4289, _4297, _4305, _5136);
    vec3 _6462 = _7042.boxCenter;
    vec3 _6463 = _7042.boxVec;
    vec3 _6464 = _7042.aabbMin;
    vec3 _6465 = _7042.aabbMax;
    float _6466 = _7042.fBoxCenterWeight;
    float _5622 = abs(_6466);
    bool _5623 = _5622 > 1.1754943508222875079687365372222e-38;
    float _7797 = _5623 ? _6466 : 1.0;
    vec3 _5635 = vec3(_7797);
    vec3 _5636 = _6462 / _5635;
    vec3 _5643 = _6463 / _5635;
    vec3 _5651 = _5636 * _5636;
    vec3 _5652 = _5643 - _5651;
    vec3 _5653 = abs(_5652);
    RectificationBox _6472 = RectificationBox(_5636, _5653, _6464, _6465, _7797);
    vec3 _7043 = _6472.boxCenter;
    vec3 _7044 = _6472.boxVec;
    vec3 _7045 = _6472.aabbMin;
    vec3 _7046 = _6472.aabbMax;
    float _7047 = _6472.fBoxCenterWeight;
    bool _4316 = _7652 > 6.099999882280826568603515625e-05;
    float _4317 = float(_4316);
    float _4320 = _7652 * _4317;
    bool _4324 = _4320 > 6.099999882280826568603515625e-05;
    float _7661;
    vec3 _7663;
    if (_4324)
    {
        float _4330 = 1.0 / _4320;
        vec3 _4331 = _7654 * _4330;
        float _4335 = _4320 * 0.04625000059604644775390625;
        RectificationBox _7053 = RectificationBox(_7043, _7044, _7045, _7046, _7047);
        vec3 _6477 = _7053.aabbMin;
        vec3 _6478 = _7053.aabbMax;
        vec3 _5661 = clamp(_4331, _6477, _6478);
        _7663 = _5661;
        _7661 = _4335;
    }
    else
    {
        _7663 = _7654;
        _7661 = _4320;
    }
    bvec3 _7799 = bvec3(_3904);
    vec3 _7800 = mix(_7663, _7043, _7799);
    float _7801 = _3904 ? 1.0 : _7661;
    float _7802 = _3904 ? 0.0 : _6863;
    RectificationBox _7059 = RectificationBox(_7043, _7044, _7045, _7046, _7047);
    AccumulationPassData _6858 = AccumulationPassData(_7059, _7800, _7801, _6862, _7802, _6864, _6865);
    RectificationBox _6879 = _6858.clippingBox;
    vec3 _7070 = _6879.boxCenter;
    vec3 _7071 = _6879.boxVec;
    vec3 _7072 = _6879.aabbMin;
    vec3 _7073 = _6879.aabbMax;
    float _7074 = _6879.fBoxCenterWeight;
    vec3 _6880 = _6858.fUpsampledColor;
    float _6881 = _6858.fUpsampledWeight;
    vec3 _6882 = _6858.fHistoryColor;
    float _6883 = _6858.fHistoryWeight;
    float _6884 = _6858.fLock;
    float _6885 = _6858.fLockContributionThisFrame;
    float _5705 = _3613 / 20.0;
    float _5788 = clamp(_5705, 0.0, 1.0);
    float _5707 = _6708.fFarthestDepthInMeters;
    float _5708 = _5707 / 20.0;
    float _5709 = 0.75 - _5708;
    float _5792 = clamp(_5709, 0.0, 1.0);
    float _5712 = 1.0 - _3612;
    float _5797 = pow(_6797, 0.5);
    float _5802 = max(_5797, _6798);
    float _5807 = max(_5712, _5802);
    float _5812 = max(_5792, _5807);
    float _5817 = max(_5788, _5812);
    float _5823 = mix(3.0, 1.0, _5817);
    float _5728 = 1.0 / _5823;
    vec3 _5731 = inversesqrt(_7071);
    vec3 _5828 = min(_5731, vec3(999999984306749440.0));
    vec3 _5735 = vec3(0.588235318660736083984375, 1.0, 1.0) * _5728;
    vec3 _5736 = _5828 * _5735;
    vec3 _5833 = min(_5736, vec3(8382229.5));
    vec3 _5742 = _6882 - _7070;
    vec3 _5744 = _5742 * _5833;
    float _5747 = dot(_5744, _5744);
    bool _5749 = _5747 > 1.0;
    vec3 _7673;
    if (_5749)
    {
        vec3 _5754 = _7071 * _5828;
        vec3 _5755 = _5754 * vec3(1.7000000476837158203125, 1.0, 1.0);
        vec3 _5757 = _5755 * _5823;
        float _5760 = inversesqrt(_5747);
        vec3 _5761 = _5744 * _5760;
        vec3 _5764 = _5761 * _5757;
        vec3 _5767 = _5764 + _7070;
        float _5768 = _6708.fLumaInstabilityFactor;
        float _5838 = max(_5768, _6885);
        float _5773 = _5838 * _3612;
        float _5775 = 1.0 - _6796;
        float _5776 = _5773 * _5775;
        float _5842 = clamp(_5776, 0.0, 1.0);
        vec3 _5848 = vec3(_5842);
        vec3 _5849 = mix(_5767, _6882, _5848);
        _7673 = _5849;
    }
    else
    {
        _7673 = _6882;
    }
    RectificationBox _7080 = RectificationBox(_7070, _7071, _7072, _7073, _7074);
    AccumulationPassData _6893 = AccumulationPassData(_7080, _6880, _6881, _7673, _6883, _6884, _6885);
    RectificationBox _6905 = _6893.clippingBox;
    vec3 _7086 = _6905.boxCenter;
    vec3 _7087 = _6905.boxVec;
    vec3 _7088 = _6905.aabbMin;
    vec3 _7089 = _6905.aabbMax;
    float _7090 = _6905.fBoxCenterWeight;
    vec3 _6906 = _6893.fUpsampledColor;
    float _6907 = _6893.fUpsampledWeight;
    vec3 _6908 = _6893.fHistoryColor;
    float _6909 = _6893.fHistoryWeight;
    float _6910 = _6893.fLock;
    float _6911 = _6893.fLockContributionThisFrame;
    bool _5861 = _6909 > 6.099999882280826568603515625e-05;
    float _5862 = float(_5861);
    float _5865 = _6909 * _5862;
    float _5871 = _5865 + _6907;
    float _5895 = max(6.099999882280826568603515625e-05, _5871);
    float _5878 = _6907 / _5895;
    float _5899 = clamp(_5878, 0.0, 1.0);
    vec3 _5905 = vec3(_5899);
    vec3 _5906 = mix(_6908, _6906, _5905);
    float _5911 = _5906.x;
    float _5913 = _5906.y;
    float _5914 = _5911 + _5913;
    float _5916 = _5906.z;
    float _5917 = _5914 - _5916;
    float _5922 = _5911 + _5916;
    float _5927 = _5911 - _5913;
    float _5930 = _5927 - _5916;
    vec3 _5931 = vec3(_5917, _5922, _5930);
    RectificationBox _7096 = RectificationBox(_7086, _7087, _7088, _7089, _7090);
    AccumulationPassData _6919 = AccumulationPassData(_7096, _6906, _6907, _5931, _5895, _6910, _6911);
    vec3 _6659 = _6919.fHistoryColor;
    float _6661 = _6919.fLock;
    vec3 _2671 = _6659 / vec3(1.0);
    vec3 _5940 = max(_2671, vec3(0.0));
    float _2681 = _5940.x;
    float _2682 = _5940.y;
    float _2683 = _5940.z;
    vec4 _2684 = vec4(_2681, _2682, _2683, _6661);
    imageStore(rw_internal_upscaled_color, _2572, _2684);
    imageStore(rw_new_locks, _2572, vec4(0.0));
}

