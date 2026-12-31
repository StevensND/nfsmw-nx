#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass luma_instability. Do not edit.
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

layout(binding = 0, rgba8) uniform writeonly image2D rw_luma_history;
layout(binding = 0) uniform sampler2D r_luma_history;
layout(binding = 1) uniform sampler2D r_current_luma;
layout(binding = 1, r16f) uniform writeonly image2D rw_luma_instability;
layout(binding = 2) uniform sampler2D r_dilated_motion_vectors;
layout(binding = 3) uniform sampler2D r_dilated_reactive_masks;

void main()
{
    ivec2 _567 = ivec2(gl_GlobalInvocationID.xy);
    vec2 _741 = texelFetch(r_dilated_motion_vectors, _567, 0).xy;
    vec2 _645 = vec2(cbFSR3Upscaler.iRenderSize);
    vec2 _646 = (vec2(_567) + vec2(0.5)) / _645;
    vec2 _656 = vec2(cbFSR3Upscaler.iPreviousFrameRenderSize);
    vec2 _661 = (_646 + (cbFSR3Upscaler.fPreviousFrameJitter / _656)) + _741;
    vec2 _791 = vec2(cbFSR3Upscaler.iMaxRenderSize);
    vec2 _792 = max(vec2(0.5), min((_646 + (cbFSR3Upscaler.fJitter / _645)) * _645, _645 - vec2(0.5))) / _791;
    vec4 _808 = textureLod(r_dilated_reactive_masks, _792, 0.0);
    vec4 _813 = textureLod(r_current_luma, _792, 0.0);
    float _814 = _813.x;
    float _866 = _661.x;
    bool _867 = _866 >= 0.0;
    bool _873;
    if (_867)
    {
        _873 = _866 <= 1.0;
    }
    else
    {
        _873 = _867;
    }
    bool _885;
    if (_873)
    {
        float _876 = _661.y;
        bool _877 = _876 >= 0.0;
        bool _883;
        if (_877)
        {
            _883 = _876 <= 1.0;
        }
        else
        {
            _883 = _877;
        }
        _885 = _883;
    }
    else
    {
        _885 = _873;
    }
    vec4 _1118;
    float _1123;
    if (_885)
    {
        vec4 _1122;
        float _1124;
        if (clamp(_808.w, 0.0, 1.0) > 0.89999997615814208984375)
        {
            vec4 _701 = (textureLod(r_luma_history, max(vec2(0.5), min(_661 * _656, _656 - vec2(0.5))) / _791, 0.0) * cbFSR3Upscaler.fDeltaPreExposure) * 1.0;
            float _925 = _701.x;
            float _1016 = max(_814, _925);
            float _1113;
            if (_1016 != 0.0)
            {
                _1113 = min(_814, _925) / _1016;
            }
            else
            {
                _1113 = 1.0;
            }
            float _1116;
            if (_1113 < 1.0)
            {
                float _943 = _701.y;
                float _1044 = max(_814, _943);
                float _1125;
                if (_1044 != 0.0)
                {
                    _1125 = min(_814, _943) / _1044;
                }
                else
                {
                    _1125 = 0.0;
                }
                float _951 = sign(_814 - _925);
                float _1129;
                if (_951 == sign(_814 - _943))
                {
                    _1129 = max(_1113, _1125);
                }
                else
                {
                    _1129 = _1113;
                }
                float _1140 = _701.z;
                float _1144 = max(_814, _1140);
                float _1151;
                if (_1144 != 0.0)
                {
                    _1151 = min(_814, _1140) / _1144;
                }
                else
                {
                    _1151 = 0.0;
                }
                float _1158;
                if (_951 == sign(_814 - _1140))
                {
                    _1158 = max(_1129, _1151);
                }
                else
                {
                    _1158 = _1129;
                }
                float _1168 = _701.w;
                float _1172 = max(_814, _1168);
                float _1179;
                if (_1172 != 0.0)
                {
                    _1179 = min(_814, _1168) / _1172;
                }
                else
                {
                    _1179 = 0.0;
                }
                float _1186;
                if (_951 == sign(_814 - _1168))
                {
                    _1186 = max(_1158, _1179);
                }
                else
                {
                    _1186 = _1158;
                }
                _1116 = float(_1186 > _1113);
            }
            else
            {
                _1116 = 0.0;
            }
            _1124 = (_1116 * float(_701.z != 0.0)) * ((((1.0 - clamp(length(_741 * vec2(3840.0, 2160.0)) * 0.0500000007450580596923828125, 0.0, 1.0)) * (1.0 - clamp(_808.y, 0.0, 1.0))) * (1.0 - clamp(_808.x, 0.0, 1.0))) * (1.0 - clamp(_808.z, 0.0, 1.0)));
            _1122 = vec4(_814, _925, _701.yz);
        }
        else
        {
            _1124 = 0.0;
            _1122 = vec4(0.0);
        }
        _1123 = _1124;
        _1118 = _1122;
    }
    else
    {
        _1123 = 0.0;
        _1118 = vec4(0.0);
    }
    imageStore(rw_luma_history, _567, _1118);
    imageStore(rw_luma_instability, _567, vec4(_1123, 0.0, 0.0, 0.0));
}

