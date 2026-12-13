"""Wrap a built zipapp for GitHub Releases. No paths from the player's machine."""
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys
from zipfile import ZipFile, ZIP_DEFLATED, ZipInfo


def engine_revision(repo, game):
    """Keep the engine pin separate from installer-only releases."""
    if game == 'Mercs':
        return subprocess.check_output([
            'git', '-C', repo, 'log', '-1', '--format=%H', '--',
            'Makefile', 'src', 'scripts', 'tools', 'shaders', 'third_party'
        ], text=True).strip()
    patch = sorted(repo.glob('*.patch'))[-1]
    with patch.open('rb') as stream:
        match = re.match(rb'From ([0-9a-f]{40}) ', stream.readline())
    if not match:
        raise ValueError(f'No engine revision in {patch.name}')
    return match[1].decode()


def share(pyz, source):
    repo = Path(__file__).resolve().parents[1]
    revision = subprocess.check_output(['git', '-C', repo, 'rev-parse', 'HEAD'], text=True).strip()
    files = {}
    with ZipFile(pyz) as app:
        meta = json.loads(app.read('manifest.json'))
        game = meta['game']
        title = meta['title']
        exe = {'MW2': 'mw2-frame-vr', 'GBL': 'gbl-frame-vr', 'Mercs': 'mercs-vr'}[game]
        # Use the compiler recorded in the ARM64 program, including on packaging hosts
        # which don't have the cross compiler installed.
        program = app.read('app/' + exe)
        compiler = re.search(rb'GCC: [^\x00\n]*? (\d+\.\d+\.\d+)\x00', program)
        allowed = {exe, 'libSDL3.so.0', 'libopenxr_loader.so.1', 'launch_frame_vr.sh',
                   'LICENSE-SDL.txt', 'LICENSE-OpenXR.txt', 'LICENSE-jsoncpp.txt', 'THIRD_PARTY.md'}
        if game == 'MW2':
            allowed.add('LICENSE')
        expected = {'app/' + name for name in allowed}
        if set(meta['hashes']) != expected or sorted(app.namelist()) != sorted(
                expected | {'__main__.py', 'disc.py', 'receive.py', 'manifest.json'}):
            raise ValueError('Unexpected installer contents')
        for path, digest in meta['hashes'].items():
            data = app.read(path)
            if sha256(data).hexdigest() != digest:
                raise ValueError(path)
            if path.startswith(('app/LICENSE', 'app/THIRD_PARTY')):
                files['Notices/' + Path(path).name] = data
        for path in ('__main__.py', 'disc.py', 'receive.py'):
            if app.read(path) != (repo / 'installer' / path).read_bytes():
                raise ValueError('Rebuild the installer before packaging')
        for key in app.namelist():
            if re.search(rb'/(home|Users|mnt)/[^/\x00 ]+/|[A-Za-z]:\\Users\\|BEGIN \w* ?PRIVATE KEY', app.read(key)):
                raise ValueError(f'Check local paths or private material in {key}')

    name = f'{game}-Steam-Frame'
    url = f'https://github.com/astromaddie/{game}-Port-work'
    files[pyz.name] = pyz.read_bytes()
    files['Install.cmd'] = f'''@echo off
setlocal
where py.exe >nul 2>nul
if errorlevel 1 (
    python "%~dp0{pyz.name}" %*
) else (
    py -3 "%~dp0{pyz.name}" %*
)
set "result=%errorlevel%"
if not "%result%"=="0" echo Check that Python 3.9 or newer and OpenSSH are installed.
if "%~1"=="" pause
exit /b %result%
'''.replace('\n', '\r\n').encode()
    files['install.sh'] = f'''#!/bin/sh
set -eu
exec python3 "$(dirname "$0")/{pyz.name}" "$@"
'''.encode()
    files['README.txt'] = f"""{title} for Steam Frame

This is the native ARM64 mission build. Bring your own DOS disc data.
I built it on BatMahn's port at https://github.com/BatMahn/{game}-Port
Source, controls and troubleshooting are at {url}

1. Extract this whole ZIP on your computer. Keep the installer files together.
   You'll need Python 3.9 or newer and the OpenSSH client. Check that you can
   sign in with ssh steamos@HOSTNAME using your Frame's address for HOSTNAME.
2. On Windows double-click Install.cmd. On Linux or macOS open a terminal in
   this folder and run sh install.sh.
3. At the first prompt enter the path to your game folder or backup file.
   Use a CUE beside its single MODE1/2352 BIN, a ZIP containing that pair,
   an ISO, the extracted disc folder or a prepared game folder with cd/.
   For the soundtrack use a mixed-mode BIN/CUE or prepared game folder.
4. Enter steamos@HOSTNAME or an SSH alias. Close games on the Frame and
   confirm the install. First-time registration restarts Steam. Updates
   preserve existing game files and saves. Start {title} from Steam.

Allow about 2 GB of temporary space on the computer and 1 GB on the Frame.
To verify the data offline from a terminal, use the command below with
your own file path. On Windows replace python3 with py -3.

python3 {pyz.name} "/path/to/backup.zip" --check

For multiple Steam profiles use --files-only and follow the manual shortcut
instructions in the repository. The installer never needs your Steam password.
""".encode()
    if game == 'GBL':
        files['Notices/fdlibm.txt'] = (source / 'src/simmath.h').read_bytes().split(b'*/', 1)[0] + b'*/\n'
    if game == 'MW2':
        # Corresponding engine source only. The upstream gamedata directory
        # contains disc assets and must stay out of release archives.
        paths = ['Makefile', 'LICENSE', 'THIRD_PARTY.md', 'tools/glview.c',
                 'third_party/miniaudio.c', 'third_party/miniaudio.h',
                 'scripts/gen_shaders.py', 'scripts/bake_shaders.py',
                 'scripts/launch_frame_vr.sh', 'scripts/build_frame_sdl.sh',
                 'scripts/steam_frame_sdl.patch']
        for pattern in ('src/*.c', 'src/*.h', 'src/third_party/*.h', 'tools/*.h',
                        'design/*.py', 'shaders/*.vert', 'shaders/*.frag', 'shaders/*.glsl'):
            paths.extend(str(p.relative_to(source)) for p in sorted(source.glob(pattern)))
        for rel in paths:
            files['Source/' + rel] = (source / rel).read_bytes()
        files['Source/BUILD.txt'] = (
            'The engine source here includes my VR patches. See LICENSE.\n'
            'Use the prerequisites in the repo README and the included build script\n'
            'in a fresh Linux directory. Pass the absolute path to this Source folder,\n'
            'then MW2 and the absolute output path for Install-MW2-Frame.pyz.\n'
            'The script downloads the pinned SDK and SDL sources and applies the SDL patch.\n'
            f'{url}/tree/{revision}\n').encode()
        for path in ('build.sh', 'package.py', '__main__.py', 'disc.py', 'receive.py'):
            files['Source/installer/' + path] = (repo / 'installer' / path).read_bytes()
    hashes = {k: sha256(v).hexdigest() for k, v in files.items()}
    info = dict(title=title, revision=revision, source=url, target='aarch64-linux-gnu',
                openxr='f2448a8797c85814aa892efc1ab8707900fbcc78',
                sdl='4578269dbafef4b8bad41f42297d8516e5d1b223',
                engine_revision=engine_revision(repo, game),
                executable_sha256=sha256(program).hexdigest(),
                gcc=compiler[1].decode() if compiler else None,
                sha256=hashes)
    files['BUILD-METADATA.json'] = (json.dumps(info, indent=2) + '\n').encode()
    output = pyz.with_name(name + '.zip')
    with ZipFile(output, 'w') as z:
        for key, data in sorted(files.items()):
            item = ZipInfo(name + '/' + key)
            item.external_attr = (0o100755 if key.endswith('.sh') else 0o100644) << 16
            z.writestr(item, data, compress_type=ZIP_DEFLATED)
    checksum = sha256(output.read_bytes()).hexdigest()
    output.with_name('SHA256SUMS').write_bytes(f'{checksum}  {output.name}\n'.encode())
    print('Built', output.name)


if __name__ == '__main__':
    share(Path(sys.argv[1]), Path(sys.argv[2]))
