#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (FSR 3.1, the reference; 2026-12-27): as mf2_nx and tw2de_nx have it, generated there by tools/fsr3/convert_fsr3.py from AMD FidelityFX FSR 3.1 (MIT; the xc1fsr port's shader sources): pass prepare_inputs. Do not edit.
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

layout(binding = 0) uniform sampler2D r_input_depth;
layout(binding = 1) uniform sampler2D r_input_color_jittered;
layout(binding = 2) uniform sampler2D r_input_motion_vectors;
layout(binding = 0, r16f) uniform writeonly image2D rw_farthest_depth_mip1;
layout(binding = 1, r16f) uniform writeonly image2D rw_current_luma;
layout(binding = 2, r32f) uniform writeonly image2D rw_dilated_depth;
layout(binding = 3, rg16f) uniform writeonly image2D rw_dilated_motion_vectors;

shared float g_fXc2fsrFarthest[64];

void main()
{
    do
    {
        if ((((gl_WorkGroupID.z * 16u) + gl_WorkGroupID.x) * 8u) >= uint(cbFSR3Upscaler.iRenderSize.x))
        {
            break;
        }
        ivec2 _920 = ivec2(gl_GlobalInvocationID.xy + uvec2(gl_WorkGroupID.z * 128u, 0u));
        vec2 _1144 = vec2(_920);
        vec2 _1148 = vec2(cbNvnDims.iDepthDims.xy);
        // TW2 (2026-11-15): the depth target's value to 0 (near) .. 1 (far): fMvEncoding.z and .w (render/fsr3.cpp;
        // 1 and 0 for a target that holds it so). The four reads of the depth input.
        vec4 _1150 = clamp(textureGather(r_input_depth, _1144 / _1148) * cbNvnDims.fMvEncoding.z + cbNvnDims.fMvEncoding.w, 0.0, 1.0);
        ivec2 _1041 = _920 + ivec2(1);
        vec4 _1161 = clamp(textureGather(r_input_depth, vec2(_1041) / _1148) * cbNvnDims.fMvEncoding.z + cbNvnDims.fMvEncoding.w, 0.0, 1.0);
        float _1044 = _1150.y;
        float _1047 = _1161.z;
        float _1050 = _1161.x;
        float _1053 = _1150.z;
        float _1056 = _1150.x;
        ivec2 _1059 = _920 + ivec2(-1, 1);
        vec4 _1167 = clamp(texelFetch(r_input_depth, _1059, 0) * cbNvnDims.fMvEncoding.z + cbNvnDims.fMvEncoding.w, 0.0, 1.0);
        float _1168 = _1167.x;
        float _1063 = _1161.y;
        float _1066 = _1150.w;
        ivec2 _1069 = _920 + ivec2(1, -1);
        vec4 _1174 = clamp(texelFetch(r_input_depth, _1069, 0) * cbNvnDims.fMvEncoding.z + cbNvnDims.fMvEncoding.w, 0.0, 1.0);
        float _1175 = _1174.x;
        ivec2 _1092 = _920 + ivec2(1, 0);
        uvec2 _1185 = uvec2(cbFSR3Upscaler.iRenderSize);
        bool _1104 = all(bvec2(all(lessThan(uvec2(_1092), _1185)), _1047 < _1044));
        float _1757;
        if (_1104)
        {
            _1757 = max(_1044, _1047);
        }
        else
        {
            _1757 = _1044;
        }
        float _2241 = _1104 ? _1047 : _1044;
        ivec2 _1889 = _920 + ivec2(0, 1);
        bool _1900 = all(bvec2(all(lessThan(uvec2(_1889), _1185)), _1050 < _2241));
        float _1905;
        if (_1900)
        {
            _1905 = max(_1757, _1050);
        }
        else
        {
            _1905 = _1757;
        }
        float _2244 = _1900 ? _1050 : _2241;
        ivec2 _1926 = _920 + ivec2(0, -1);
        bool _1937 = all(bvec2(all(lessThan(uvec2(_1926), _1185)), _1053 < _2244));
        float _1942;
        if (_1937)
        {
            _1942 = max(_1905, _1053);
        }
        else
        {
            _1942 = _1905;
        }
        float _2247 = _1937 ? _1053 : _2244;
        ivec2 _1963 = _920 + ivec2(-1, 0);
        bool _1974 = all(bvec2(all(lessThan(uvec2(_1963), _1185)), _1056 < _2247));
        float _1979;
        if (_1974)
        {
            _1979 = max(_1942, _1056);
        }
        else
        {
            _1979 = _1942;
        }
        float _2250 = _1974 ? _1056 : _2247;
        bool _2011 = all(bvec2(all(lessThan(uvec2(_1059), _1185)), _1168 < _2250));
        float _2016;
        if (_2011)
        {
            _2016 = max(_1979, _1168);
        }
        else
        {
            _2016 = _1979;
        }
        float _2253 = _2011 ? _1168 : _2250;
        bool _2048 = all(bvec2(all(lessThan(uvec2(_1041), _1185)), _1063 < _2253));
        float _2053;
        if (_2048)
        {
            _2053 = max(_2016, _1063);
        }
        else
        {
            _2053 = _2016;
        }
        float _2256 = _2048 ? _1063 : _2253;
        ivec2 _2074 = _920 + ivec2(-1);
        bool _2085 = all(bvec2(all(lessThan(uvec2(_2074), _1185)), _1066 < _2256));
        float _2090;
        if (_2085)
        {
            _2090 = max(_2053, _1066);
        }
        else
        {
            _2090 = _2053;
        }
        float _2259 = _2085 ? _1066 : _2256;
        bool _2122 = all(bvec2(all(lessThan(uvec2(_1069), _1185)), _1175 < _2259));
        float _2127;
        if (_2122)
        {
            _2127 = max(_2090, _1175);
        }
        else
        {
            _2127 = _2090;
        }
        float _2262 = _2122 ? _1175 : _2259;
        vec4 _1213 = texelFetch(r_input_motion_vectors, mix(mix(mix(mix(mix(mix(mix(mix(_920, _1092, bvec2(_1104)), _1889, bvec2(_1900)), _1926, bvec2(_1937)), _1963, bvec2(_1974)), _1059, bvec2(_2011)), _1041, bvec2(_2048)), _2074, bvec2(_2085)), _1069, bvec2(_2122)), 0);
        vec2 _1215 = _1213.xy;
        vec2 _1752;
        if (cbNvnDims.fMvEncoding.x > 0.5)
        {
            uint _1224 = uint((_1213.w * 3.0) + 0.5);
            vec2 _1227 = _1215 * _1215;
            vec2 _1751;
            if ((_1224 & 1u) != 0u)
            {
                vec2 _1727 = _1227;
                _1727.x = -_1227.x;
                _1751 = _1727;
            }
            else
            {
                _1751 = _1227;
            }
            vec2 _1753;
            if ((_1224 & 2u) != 0u)
            {
                vec2 _1730 = _1751;
                _1730.y = -_1751.y;
                _1753 = _1730;
            }
            else
            {
                _1753 = _1751;
            }
            _1752 = _1753;
        }
        else
        {
            _1752 = _1215;
        }
        vec2 _1258 = ((_1752 * cbNvnDims.fMvDecode.xy) + cbNvnDims.fMvDecode.zw) * cbFSR3Upscaler.fMotionVectorScale;
        vec2 _1302 = vec2(cbFSR3Upscaler.iRenderSize);
        vec2 _1415 = ((((_1144 + vec2(0.5)) / _1302) + (_1258 * float(length(_1258 * vec2(3840.0, 2160.0)) > mix(0.25, 0.75, clamp(min((cbFSR3Upscaler.fDeviceToViewDepth.y / (_2262 - cbFSR3Upscaler.fDeviceToViewDepth.x)) * cbFSR3Upscaler.fViewSpaceToMetersFactor, 65504.0) * 0.00999999977648258209228515625, 0.0, 1.0))))) * _1302) - vec2(0.5);
        ivec2 _1418 = ivec2(floor(_1415));
        vec2 _1458 = fract(_1415);
        float _1427 = _1458.x;
        float _1428 = 1.0 - _1427;
        float _1430 = _1458.y;
        float _1431 = 1.0 - _1430;
        if ((_1428 * _1431) > 0.0006099999882280826568603515625)
        {
            if (all(lessThan(uvec2(_1418), _1185)))
            {
                uint _1480 = atomicMin(g_ReconDepth.data[(uint(_1418.y) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_1418.x)], floatBitsToUint(_2262));
            }
        }
        if ((_1427 * _1431) > 0.0006099999882280826568603515625)
        {
            ivec2 _1782 = _1418 + ivec2(1, 0);
            if (all(lessThan(uvec2(_1782), _1185)))
            {
                uint _1802 = atomicMin(g_ReconDepth.data[(uint(_1782.y) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_1782.x)], floatBitsToUint(_2262));
            }
        }
        if ((_1428 * _1430) > 0.0006099999882280826568603515625)
        {
            ivec2 _1818 = _1418 + ivec2(0, 1);
            if (all(lessThan(uvec2(_1818), _1185)))
            {
                uint _1838 = atomicMin(g_ReconDepth.data[(uint(_1818.y) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_1818.x)], floatBitsToUint(_2262));
            }
        }
        if ((_1427 * _1430) > 0.0006099999882280826568603515625)
        {
            ivec2 _1854 = _1418 + ivec2(1);
            if (all(lessThan(uvec2(_1854), _1185)))
            {
                uint _1874 = atomicMin(g_ReconDepth.data[(uint(_1854.y) * uint(cbFSR3Upscaler.iMaxRenderSize.x)) + uint(_1854.x)], floatBitsToUint(_2262));
            }
        }
        imageStore(rw_dilated_motion_vectors, _920, vec4(_1258, 0.0, 0.0));
        imageStore(rw_dilated_depth, _920, vec4(_2262, 0.0, 0.0, 0.0));
        g_fXc2fsrFarthest[gl_LocalInvocationIndex] = unpackHalf2x16(packHalf2x16(vec2(min((cbFSR3Upscaler.fDeviceToViewDepth.y / (_2127 - cbFSR3Upscaler.fDeviceToViewDepth.x)) * cbFSR3Upscaler.fViewSpaceToMetersFactor, 65504.0), 0.0))).x;
        barrier();
        if ((gl_LocalInvocationIndex & 9u) == 0u)
        {
            uint _1576 = ((_920.y + 1) < cbFSR3Upscaler.iRenderSize.y) ? 8u : 0u;
            uint _1587 = gl_LocalInvocationIndex + uint((_920.x + 1) < cbFSR3Upscaler.iRenderSize.x);
            imageStore(rw_farthest_depth_mip1, _920 >> ivec2(1), vec4((((g_fXc2fsrFarthest[gl_LocalInvocationIndex] + g_fXc2fsrFarthest[gl_LocalInvocationIndex + _1576]) + g_fXc2fsrFarthest[_1587]) + g_fXc2fsrFarthest[_1587 + _1576]) * 0.25, 0.0, 0.0, 0.0));
        }
        imageStore(rw_current_luma, _920, vec4(dot(max(vec3(0.0), texelFetch(r_input_color_jittered, _920, 0).xyz), vec3(0.2125999927520751953125, 0.715200006961822509765625, 0.072200000286102294921875)), 0.0, 0.0, 0.0));
        break;
    } while(false);
}

