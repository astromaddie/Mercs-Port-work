"""Read the original DOS disc without mounting it or running the DOS installer."""
import re
import shutil
import wave
import zipfile
from pathlib import Path, PurePosixPath

LIMIT = 1200 * 1024 * 1024


def safe_name(name):
    if (not name or name in ('.', '..') or name.endswith((' ', '.'))
            or re.search(r'[\x00-\x1f\\/:*?"<>|]', name)
            or name.split('.')[0].upper() in {'CON', 'PRN', 'AUX', 'NUL', 'COM1', 'LPT1'}):
        raise ValueError(f'Unsafe disc filename {name!r}')
    return name


def unpack(archive, dest):
    # Pull only the disc pair out of a backup. Never extract paths from the ZIP.
    with zipfile.ZipFile(archive) as z:
        cues = [i for i in z.infolist() if i.filename.lower().endswith('.cue')]
        if len(cues) != 1 or cues[0].file_size > 65536:
            raise ValueError('Expected one CUE sheet in the ZIP.')
        cue = cues[0]
        sheet = z.read(cue)
        name = image_name(sheet)
        image = str(PurePosixPath(cue.filename).parent / name)
        bins = [i for i in z.infolist() if i.filename.lower() == image.lower()]
        if len(bins) != 1 or bins[0].file_size > LIMIT:
            raise ValueError('Missing or oversized BIN in ZIP.')
        with z.open(bins[0]) as src, (dest / name).open('xb') as out:
            shutil.copyfileobj(src, out, 1024 * 1024)
        path = dest / 'disc.cue'
        path.write_bytes(sheet)
        return path


def image_name(sheet):
    files = re.findall(r'(?im)^\s*FILE\s+"?([^"\r\n]+?)"?\s+BINARY\s*$', sheet.decode('ascii'))
    if len(files) != 1 or not files[0].lower().endswith('.bin'):
        raise ValueError('Use a single BIN file with one CUE sheet.')
    return safe_name(files[0])


def read_disc(image, cd, raw):
    """Extract the ISO 9660 data track. Reject cycles and excessive extents."""
    sector = 2352 if raw else 2048
    remaining = LIMIT
    seen = set()
    with image.open('rb') as src:
        def blocks(start, size):
            src.seek(start * sector)
            while size:
                count = min(256, (size + 2047) // 2048)
                buf = src.read(count * sector)
                if len(buf) != count * sector:
                    raise ValueError('Truncated disc image.')
                if raw:
                    buf = b''.join(buf[i+16:i+2064] for i in range(0, len(buf), 2352))
                yield buf[:size]
                size -= min(size, len(buf))

        def visit(entry, path, depth):
            nonlocal remaining
            start = int.from_bytes(entry[2:6], 'little')
            size = int.from_bytes(entry[10:14], 'little')
            remaining -= size
            if remaining < 0 or depth > 12:
                raise ValueError('Disc exceeds extraction limits.')
            if not entry[25] & 2:
                with path.open('xb') as out:
                    for buf in blocks(start, size):
                        out.write(buf)
                return
            if start in seen or size > 4 * 1024 * 1024:
                raise ValueError('Invalid ISO directory.')
            seen.add(start)
            path.mkdir()
            data = b''.join(blocks(start, size))
            i = 0
            while i < size:
                length = data[i]
                if not length:
                    i = (i // 2048 + 1) * 2048
                    continue
                row = data[i:i+length]
                i += length
                if len(row) < 34 or len(row) < 33 + row[32]:
                    raise ValueError('Bad ISO directory entry.')
                name = row[33:33+row[32]]
                if name not in (b'\x00', b'\x01'):
                    part = name.decode('ascii').split(';')[0].rstrip('.')
                    visit(row, path / safe_name(part), depth + 1)

        pvd = next(blocks(16, 2048))
        if pvd[:7] != b'\x01CD001\x01':
            raise ValueError('Expected an ISO 9660 data track.')
        visit(pvd[156:190], cd, 0)


def read_cue(cue, root, game):
    if cue.stat().st_size > 65536:
        raise ValueError('Oversized CUE sheet.')
    sheet = cue.read_bytes()
    name = image_name(sheet)
    images = [p for p in cue.parent.iterdir() if p.name.lower() == name.lower()]
    if len(images) != 1 or images[0].is_symlink():
        raise ValueError('Place the matching BIN beside the CUE.')
    image = images[0]
    size = image.stat().st_size
    if size > LIMIT or size % 2352:
        raise ValueError('Invalid raw BIN size.')
    tracks = re.split(r'(?im)^\s*TRACK\s+', sheet.decode('ascii'))[1:]
    if not tracks or not tracks[0].upper().startswith('01 MODE1/2352'):
        raise ValueError('Expected a MODE1/2352 disc.')
    audio = []
    for num, track in enumerate(tracks, 1):
        m = re.search(r'INDEX\s+01\s+(\d+):(\d+):(\d+)', track)
        if not m or (num > 1 and not track.upper().startswith(f'{num:02} AUDIO')):
            raise ValueError('Unsupported CUE track format.')
        minutes, seconds, frames = map(int, m.groups())
        pos = ((minutes * 60 + seconds) * 75 + frames) * 2352
        if num == 1 and pos != 0 or pos >= size or audio and pos <= audio[-1]:
            raise ValueError('Invalid track offsets.')
        audio.append(pos)
    read_disc(image, root / 'cd', True)
    if game == 'MW2':
        shutil.copyfile(image, root / 'cd' / name)
        (root / 'cd' / (Path(name).stem + '.CUE')).write_bytes(sheet)
    elif len(audio) > 1:
        (root / 'music').mkdir()
        with image.open('rb') as src:
            for num, (start, end) in enumerate(zip(audio[1:], audio[2:] + [size]), 2):
                src.seek(start)
                with wave.open(str(root / 'music' / f'Track{num:02}.wav'), 'wb') as out:
                    out.setparams((2, 2, 44100, 0, 'NONE', ''))
                    while src.tell() < end:
                        buf = src.read(min(1048576, end - src.tell()))
                        if not buf:
                            raise ValueError('Truncated audio track.')
                        out.writeframesraw(buf)
