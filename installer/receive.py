"""Frame-side receiver. Only activate files after checking the entire stream."""
import binascii
import contextlib
import fcntl
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time


def string(value):
    return value.encode() + b'\0'


def field(key, value):
    if isinstance(value, int):
        return b'\x02' + string(key) + struct.pack('<I', value)
    if isinstance(value, bytes):
        return b'\0' + string(key) + value + b'\x08'
    return b'\x01' + string(key) + string(value)


def parse(data, i=0):
    entries = {}
    while data[i] != 8:
        kind = data[i]
        end = data.index(0, i + 1)
        key = data[i+1:end].decode().lower()
        i = end + 1
        if kind == 0:
            val, i = parse(data, i)
        elif kind == 1:
            end = data.index(0, i)
            val = data[i:end].decode()
            i = end + 1
        elif kind == 2:
            val = struct.unpack_from('<I', data, i)[0]
            i += 4
        else:
            raise ValueError('Unsupported Steam shortcut format.')
        entries[key] = val
    return entries, i + 1


def shortcut(steam, base, title):
    profiles = [p for p in steam.glob('userdata/*/config') if p.parent.name.isdigit()
                and p.parent.name != '0']
    if len(profiles) != 1:
        raise ValueError('Expected one Steam profile. Sign in or use --files-only.')
    path = profiles[0] / 'shortcuts.vdf'
    old = path.read_bytes() if path.exists() else field('shortcuts', b'') + b'\x08'
    doc, end = parse(old)
    if end != len(old) or list(doc) != ['shortcuts'] or not old.endswith(b'\x08\x08'):
        raise ValueError('Unrecognized Steam shortcut data.')
    rows = doc['shortcuts']
    exe = str(base / 'app/launch_frame_vr.sh')
    appid = binascii.crc32(('"' + exe + '"' + title).encode()) | 0x80000000
    for row in rows.values():
        if row.get('exe', '').strip('"') == exe:
            return {}
        if row.get('appid') == appid or row.get('appname') == title:
            raise ValueError('Another shortcut uses this name or ID. Use --files-only.')
    item = dict(appid=appid, appname=title, Exe=f'"{exe}"', StartDir=f'"{base}/app"',
                icon='', ShortcutPath='', LaunchOptions='', IsHidden=0, AllowDesktopConfig=1,
                AllowOverlay=1, OpenVR=1, Devkit=0, DevkitGameID='', DevkitOverrideAppID=0,
                LastPlayTime=0, FlatpakAppID='', tags=b'')
    index = str(max(map(int, rows), default=-1) + 1)
    entry = field(index, b''.join(field(k, v) for k, v in item.items()))
    config = steam / 'config/config.vdf'
    text = config.read_bytes().decode()
    match = re.search(r'(?m)^([ \t]*)"CompatToolMapping"\s*\{\r?\n', text)
    if not match:
        # A clean Steam profile can have no per-game overrides yet.
        match = re.search(r'(?m)^([ \t]*)"Steam"\s*\{\r?\n', text)
        if not match:
            raise ValueError('Cannot locate Steam settings. Use --files-only.')
        pos = match.end()
        text = text[:pos] + '\t"CompatToolMapping"\n\t{\n\t}\n' + text[pos:]
        match = re.search(r'(?m)^([ \t]*)"CompatToolMapping"\s*\{\r?\n', text)
    pos = match.end()
    stop = re.search(r'(?m)^' + re.escape(match[1]) + r'\}', text[pos:])
    if not stop or f'"{appid}"' in text[pos:pos+stop.start()]:
        raise ValueError('Check the existing Steam compatibility settings.')
    indent = match[1] + '\t'
    block = (f'"{appid}"\n{{\n\t"name"\t\t"SteamLinuxRuntime_4-arm64"\n'
             '\t"config"\t\t""\n\t"priority"\t\t"250"\n}\n')
    mapping = ''.join(indent + line for line in block.splitlines(True))
    return {path: old[:-2] + entry + old[-2:], config: (text[:pos] + mapping + text[pos:]).encode()}


def idle():
    ps = subprocess.check_output(['ps', '-eo', 'args'], text=True)
    if 'SteamLaunch AppId=' in ps or re.search(r'/(mw2-frame-vr|mercs-vr|gbl-frame-vr)(?:\s|$)', ps):
        raise RuntimeError('Close the running game and retry.')


@contextlib.contextmanager
def registration(steam, base, info):
    if not info['register'] or not shortcut(steam, base, info['title']):
        yield {}
        return
    service = ['systemctl', '--user']
    active = subprocess.run(service + ['is-active', '-q', 'steam.service']).returncode == 0
    try:
        if active:
            subprocess.run(service + ['stop', 'steam.service'], check=True)
        if subprocess.run(['pgrep', '-x', 'steam'], capture_output=True).returncode != 1:
            raise RuntimeError('Exit Steam before adding the shortcut.')
        yield shortcut(steam, base, info['title'])
    finally:
        if active:
            subprocess.run(service + ['start', 'steam.service'], check=True)


def receive(stream, base, stage, files):
    if shutil.disk_usage(base).free < sum(row[1] for row in files) + 32 * 1024**2:
        raise OSError('Insufficient free space on Frame.')
    for key, size, expected in files:
        parts = key.split('/')
        if parts[0] not in ('game', 'app') or any(p in ('', '.', '..') for p in parts):
            raise ValueError('Invalid installer path.')
        dest = base
        for part in parts:
            dest /= part
            if dest.is_symlink():
                raise ValueError(f'Refusing to follow {dest}')
        path = stage / key
        path.parent.mkdir(parents=True, exist_ok=True)
        h = hashlib.sha256()
        with path.open('xb') as out:
            while size > 0:
                chunk = stream.read(min(size, 1048576))
                if not chunk:
                    raise ValueError('Incomplete transfer.')
                h.update(chunk)
                out.write(chunk)
                size -= len(chunk)
        if h.hexdigest() != expected:
            raise ValueError('Checksum failed for ' + key)
        if key.startswith('app/') and (key.endswith('.sh') or key.endswith('-vr')):
            path.chmod(0o755)


def activate(base, stage, files, settings):
    changes = {}
    for key, _, expected in files:
        dest = base / key
        if key.startswith('game/') and dest.exists():
            if not dest.is_file():
                raise ValueError(f'Check existing game data at {dest}')
            if key.endswith(('/MW2.PRJ', '/DATABASE.MW2')):
                with dest.open('rb') as old:
                    if hashlib.file_digest(old, 'sha256').hexdigest() != expected:
                        raise ValueError(f'Different edition already installed at {dest}')
            continue
        changes[dest] = stage / key
    for i, (path, content) in enumerate(settings.items()):
        if path.is_symlink():
            raise ValueError(f'Refusing to replace {path}')
        if path.exists():
            shutil.copy2(path, path.with_name(path.name + '.backup-' + str(time.time_ns())))
        new = stage / f'steam-{i}'
        new.write_bytes(content)
        changes[path] = new
    undo = []
    try:
        for i, (dest, new) in enumerate(changes.items()):
            dest.parent.mkdir(parents=True, exist_ok=True)
            backup = None
            if dest.exists():
                backup = stage / f'previous-{i}'
                os.link(dest, backup)
            new.replace(dest)
            undo.append((dest, backup))
    except BaseException:
        for dest, backup in reversed(undo):
            if backup:
                backup.replace(dest)
            else:
                dest.unlink()
        raise


def install(stream, share):
    info = json.loads(stream.readline())
    if info['game'] not in ('MW2', 'GBL', 'Mercs'):
        raise ValueError('Unknown title.')
    base = share / (info['game'].lower() + '-frame-vr')
    if base.is_symlink():
        raise ValueError('Unexpected game directory link.')
    base.mkdir(mode=0o700, exist_ok=True)
    with (share / '.mechwarrior-install.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        idle()
        with tempfile.TemporaryDirectory(dir=base) as tmp:
            stage = Path(tmp)
            receive(stream, base, stage, info['files'])
            idle()
            with registration(share / 'Steam', base, info) as edits:
                activate(base, stage, info['files'], edits)
    print('Installed', info['title'], 'in', base)


if __name__ == '__main__':
    os.umask(0o077)
    if platform.machine() != 'aarch64':
        sys.exit('Expected an ARM64 Steam Frame.')
    try:
        install(sys.stdin.buffer, Path.home() / '.local/share')
    except Exception as exc:
        sys.exit(f'Frame install failed: {exc}')
