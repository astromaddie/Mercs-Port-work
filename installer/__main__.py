"""Install a locally built MechWarrior port over one SSH connection."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

from disc import read_cue, read_disc, safe_name, unpack


def data_files(source, temp, game):
    part = {'MW2': 'MECH2', 'GBL': 'GBL', 'Mercs': 'MERCS'}[game]
    if source.is_file():
        if source.suffix.lower() == '.zip':
            source = unpack(source, temp)
        if source.suffix.lower() == '.cue':
            read_cue(source, temp, game)
        elif source.suffix.lower() == '.iso':
            read_disc(source, temp / 'cd', False)
        else:
            raise ValueError('Choose a game directory, .zip, .iso or .cue file.')
        source = temp
    if not source.is_dir():
        raise ValueError(f'Cannot find {source}')
    if (source / 'cd').is_dir():
        folders = {'cd': source / 'cd', 'music': source / 'music'}
        if game == 'MW2':
            folders['install'] = source / 'install'
    else:
        folders = {'cd': source}
    files = {}
    for prefix, folder in folders.items():
        if folder.is_symlink():
            raise ValueError(f'Unexpected link {folder}')
        if not folder.is_dir():
            continue
        for path in folder.rglob('*'):
            if path.is_symlink():
                raise ValueError(f'Unexpected link {path}')
            if path.is_dir() or path.name.startswith('.') or '__MACOSX' in path.parts:
                continue
            if not path.is_file():
                raise ValueError(f'Unexpected file {path}')
            sub = '/'.join(safe_name(s) for s in path.relative_to(folder).parts)
            if prefix == 'music':
                if not re.fullmatch(r'(?i)track\d+\.(wav|mp3|flac)', sub):
                    continue
            elif not (game == 'MW2' and prefix == 'cd' and path.suffix.lower() in ('.bin', '.cue')):
                sub = sub.upper()
            key = f'game/{prefix}/{sub}'
            if key in files:
                raise ValueError(f'Duplicate disc name {key}')
            files[key] = path
    cd = f'game/cd/{part}/'
    if game == 'MW2' and not any(k.startswith('game/install/') for k in files):
        files.update({'game/install/' + k[len(cd):]: v for k, v in files.items()
                      if k.startswith(cd)})
    required = [cd + 'MW2.PRJ', cd + 'DATABASE.MW2']
    if game == 'MW2':
        required += ['game/install/MW2.PRJ', 'game/install/DATABASE.MW2']
    if game == 'Mercs':
        required.append('game/cd/PRODUCT.INI')
    for k in required:
        if k not in files or not files[k].stat().st_size:
            raise ValueError(f'Missing {k}. Check the disc and edition.')
        if k.endswith('.PRJ'):
            with files[k].open('rb') as f:
                head = f.read(8)
                if (head[:4] != b'PROJ' or files[k].stat().st_size < 1000000
                        or int.from_bytes(head[4:], 'little') > files[k].stat().st_size):
                    raise ValueError(f'Invalid or truncated {k}')
    return files


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(1048576), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    with zipfile.ZipFile(sys.argv[0]) as package, tempfile.TemporaryDirectory() as tmp:
        info = json.loads(package.read('manifest.json'))
        parser = argparse.ArgumentParser(description='Install ' + info['title'] + ' on Steam Frame')
        parser.add_argument('data', nargs='?', help='Game folder, ZIP containing a BIN/CUE pair, CUE or ISO')
        parser.add_argument('host', nargs='?', help='SSH destination (default: frame)')
        parser.add_argument('--check', action='store_true', help='Verify locally without contacting the headset')
        parser.add_argument('--files-only', action='store_true', help='Skip Steam registration')
        args = parser.parse_args()
        src = args.data or input('Game data path: ').strip().strip('"')
        args.host = args.host or ('frame' if args.check else input('Frame SSH host [frame]: ').strip() or 'frame')
        if not src or not re.fullmatch(r'(?:[\w.][\w.-]*@)?[\w][\w.-]*', args.host):
            parser.error('Supply a game path and a valid SSH host or alias.')
        print('Checking', info['title'], flush=True)
        root = Path(tmp)
        files = data_files(Path(src).expanduser(), root, info['game'])
        for key, expected in info.pop('hashes').items():
            if not re.fullmatch(r'app/[\w.-]+', key) or key.endswith(('/.', '/..')):
                raise ValueError('Invalid package entry.')
            file = root / key
            file.parent.mkdir(exist_ok=True)
            file.write_bytes(package.read(key))
            if digest(file) != expected:
                raise ValueError(f'Damaged installer file {key}')
            files[key] = file
        info['register'] = not args.files_only
        info['files'] = [[k, p.stat().st_size, digest(p)] for k, p in sorted(files.items())]
        print(len(files), 'files verified,', sum(row[1] for row in info['files']) // 1048576, 'MiB', flush=True)
        if args.check:
            return
        if not args.files_only:
            print('Close any games first. Adding a new library entry restarts Steam on the Frame.')
        if input(f'Install on {args.host}? [y/N] ').strip().lower() not in ('y', 'yes'):
            print('Cancelled.')
            return
        code = package.read('receive.py')
        cmd = f"python3 -c 'import sys;exec(sys.stdin.buffer.read({len(code)}))'"
        with subprocess.Popen(['ssh', '-T', args.host, cmd], stdin=subprocess.PIPE) as proc:
            with proc.stdin as pipe:
                pipe.write(code)
                pipe.write(json.dumps(info).encode() + b'\n')
                for key, size, expected in info['files']:
                    with files[key].open('rb') as f:
                        shutil.copyfileobj(f, pipe, 1048576)
            if proc.wait():
                raise RuntimeError('Frame installation failed. See the message above.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ValueError, zipfile.BadZipFile, EOFError) as exc:
        sys.exit(f'Install failed: {exc}')
