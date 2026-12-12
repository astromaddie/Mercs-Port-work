"""Run from the repository root with glslc on PATH."""
from pathlib import Path
import struct
import subprocess

root = Path(__file__).resolve().parents[1]
with (root/'src/xr_dashboard_spv.h').open('w', newline='\n') as output:
    output.write('/* SPIR-V from scripts/bake_shaders.py */\n')
    for stage in ('vert','frag'):
        data = subprocess.check_output(['glslc','-O','--target-env=vulkan1.0',
                                        str(root/f'shaders/dashboard.{stage}'),'-o','-'])
        words = struct.unpack(f'<{len(data)//4}I',data)
        output.write('static const uint32_t dash_'+stage+'[] = {\n')
        for i in range(0,len(words),8):
            output.write('    '+', '.join(hex(w) for w in words[i:i+8])+',\n')
        output.write('};\n')
