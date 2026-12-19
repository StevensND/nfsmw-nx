#!/usr/bin/env python3
"""nfsmw-nx (2026-12-19): the sky glow's two other looks (nfsmw_resplandor_cielo, the menu's Picture tab) in the game's
bright pass, pixel shader E849A9F6D3323B87. Run by tools/switch_shaders.ps1 on the early-alpha HLSL.

The original subtracts the threshold channel by channel: with a deep blue sky only blue passes, and the glow over trees
and roofs comes out pure blue. natural keeps the original's strength and gives it the source's hue; suave (soft) takes
the threshold on the luminance. The mode is c0.y (g_fMiddleGray, whose x alone the game's shader reads): 1001 natural,
1002 soft, anything else the original, exactly. The motor's layer writes it (app/src/nfsmw_motor/shaders.cpp).

    py tools/nfsmw_resplandor.py <early_alpha_hlsl folder>
"""
import os
import re
import sys

MARK = '// nfsmw-nx: the sky glow (tools/nfsmw_resplandor.py)'

path = os.path.join(sys.argv[1], 'ps_e849a9f6d3323b87.hlsl')
text = open(path, encoding='utf-8', newline='').read()
if MARK in text:
    print('nfsmw_resplandor: already done')
    sys.exit(0)
sub = re.compile(r'^\tr1\.xyz = renutXMul\(r1\.zyw, r1\.xxx\) \+ -g_fBrightPassThreshold\.xxx;\r?\n', re.M)
out = re.compile(r'^\toC0\.xyz = max\(r1\.xyz, c255\.yyy\);\r?\n', re.M)
if len(sub.findall(text)) != 1 or len(out.findall(text)) != 1:
    sys.exit('nfsmw_resplandor: the bright pass is not the one this tool knows')
text = sub.sub(lambda m: '\t' + MARK + '\n\tfloat3 nfsmwColor = r1.zyw * r1.xxx;\n' + m.group(0), text)
text = out.sub(lambda m: m.group(0) +
               '\tif (g_fMiddleGray.y > 1000.5 && g_fMiddleGray.y < 1001.5) {\n'
               '\t\tfloat nfsmwSum = oC0.x + oC0.y + oC0.z;\n'
               '\t\toC0.xyz = nfsmwColor * (nfsmwSum / max(nfsmwColor.x + nfsmwColor.y + nfsmwColor.z, 0.0001));\n'
               '\t} else if (g_fMiddleGray.y > 1001.5 && g_fMiddleGray.y < 1002.5) {\n'
               '\t\tfloat nfsmwLum = dot(nfsmwColor, float3(0.2125, 0.7154, 0.0721));\n'
               '\t\toC0.xyz = nfsmwColor * (max(nfsmwLum - g_fBrightPassThreshold.x, 0.0) / max(nfsmwLum, 0.0001));\n'
               '\t}\n', text)
open(path, 'w', encoding='utf-8', newline='').write(text)
print('nfsmw_resplandor: the bright pass has the three looks')
