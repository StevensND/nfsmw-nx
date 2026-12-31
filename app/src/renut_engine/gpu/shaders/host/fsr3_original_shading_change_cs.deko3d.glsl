#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass shading_change. Do not edit.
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

layout(binding = 0) uniform sampler2D r_spd_mips;
layout(binding = 0, r8) uniform writeonly image2D rw_shading_change;

void main()
{
    ivec2 _317 = ivec2(gl_GlobalInvocationID.xy);
    vec2 _399 = vec2(cbFSR3Upscaler.iRenderSize);
    ivec2 _401 = ivec2(_399 * 0.5);
    if (all(lessThan(uvec2(_317), uvec2(_401))))
    {
        vec2 _358 = vec2(_401);
        vec2 _532 = max(vec2(0.5), min((((vec2(_317) + vec2(0.5)) / _358) + (cbFSR3Upscaler.fJitter / _399)) * _358, _358 - vec2(0.5))) / vec2(cbNvnDims.iSpdMipDims[0u].xy);
        vec4 _550 = textureLod(r_spd_mips, _532, 0.0);
        float _474 = abs(_550.x * _550.y);
        vec4 _629 = textureLod(r_spd_mips, _532, 1.0);
        float _634 = abs(_629.x * _629.y);
        vec4 _646 = textureLod(r_spd_mips, _532, 2.0);
        float _651 = abs(_646.x * _646.y);
        float _582;
        if (_474 > 0.0)
        {
            _582 = max(0.0, _474);
        }
        else
        {
            _582 = 0.0;
        }
        float _600;
        if (_634 > 0.0)
        {
            _600 = max(_582, _634);
        }
        else
        {
            _600 = _582;
        }
        float _618;
        if (_651 > 0.0)
        {
            _618 = max(_600, _651);
        }
        else
        {
            _618 = _600;
        }
        imageStore(rw_shading_change, _317, vec4(clamp(_618, 0.0, 1.0), 0.0, 0.0, 0.0));
    }
}

