"""Build a portable Python zipapp from a fixed list of runtime files."""
import hashlib
import json
from pathlib import Path
import sys
import zipfile


def build(game, src, sdk, output):
    title, binary = {
        'MW2': ('MechWarrior 2 VR', 'mw2-frame-vr'),
        'GBL': ("MechWarrior 2: Ghost Bear's Legacy VR", 'gbl-frame-vr'),
        'Mercs': ('MechWarrior 2: Mercenaries VR', 'mercs-vr')
    }[game]
    app = {
        binary: src / ('mercs-vr' if game == 'Mercs' else 'glview'),
        'libopenxr_loader.so.1': sdk / 'lib/libopenxr_loader.so.1',
        'libSDL3.so.0': sdk / 'lib/libSDL3.so.0',
        'launch_frame_vr.sh': src / 'scripts/launch_frame_vr.sh',
        'LICENSE-SDL.txt': sdk / 'share/licenses/SDL3/LICENSE.txt',
        'LICENSE-OpenXR.txt': sdk / 'share/doc/openxr/LICENSE',
        'LICENSE-jsoncpp.txt': sdk.parent / 'xr/src/external/jsoncpp/LICENSE',
        'THIRD_PARTY.md': src / 'THIRD_PARTY.md',
    }
    if game == 'MW2':
        app['LICENSE'] = src / 'LICENSE'
    hashes = {}
    tmp = output.with_suffix('.pyz.tmp')
    try:
        with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as z:
            for name in ('__main__.py', 'disc.py', 'receive.py'):
                z.write(Path(__file__).parent / name, name)
            for name, path in app.items():
                data = path.read_bytes()
                if name in (binary, 'libSDL3.so.0', 'libopenxr_loader.so.1'):
                    if data[:6] != b'\x7fELF\x02\x01' or data[18:20] != b'\xb7\x00':
                        raise ValueError(f'Expected ARM64 ELF for {name}')
                if name == 'launch_frame_vr.sh':
                    data = data.replace(b'\r\n', b'\n')
                key = 'app/' + name
                hashes[key] = hashlib.sha256(data).hexdigest()
                z.writestr(key, data)
            z.writestr('manifest.json', json.dumps(dict(game=game, title=title, hashes=hashes)))
        tmp.replace(output)
    finally:
        tmp.unlink(missing_ok=True)
    print('Built', output)


if __name__ == '__main__':
    build(sys.argv[1], *map(Path, sys.argv[2:]))
