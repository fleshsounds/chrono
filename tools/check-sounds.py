"""Checks Chrono 2's sounds against the files they come from and against FFmpeg (needs numpy and an
ffmpeg with libopus; FFMPEG names another one). From the repository's root:
  mkdir -p artifacts/sonidos && build/Chrono.exe --sounds 'artifacts\\sonidos'
  python tools/check-sounds.py artifacts/sonidos
Nothing is played. The length in samples has to be the file's, the samples FFmpeg's, and the mixer's
laps, fades and crossfade what they should be, sample by sample.
"""
import os, struct, subprocess, sys

import numpy as np

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
OUT = sys.argv[1]
FFMPEG = os.environ.get('FFMPEG', os.path.expanduser('~/bin/ffmpeg'))
failed = False


def check(name, ok, detail):
    global failed
    failed = failed or not ok
    print(('ok   ' if ok else 'MAL  ') + name + ': ' + detail)


def ours(name):
    return np.fromfile(os.path.join(OUT, name + '.f32'), '<f4').reshape(-1, 2)


def file_length(path):  # the last page's sample less the pre-skip, read from the pages themselves
    data, at, last, skip = open(path, 'rb').read(), 0, 0, None
    while data[at:at + 4] == b'OggS':
        last = struct.unpack_from('<q', data, at + 6)[0]
        body = at + 27 + data[at + 26]
        if skip is None:
            skip = struct.unpack_from('<H', data, body + 10)[0]
        at = body + sum(data[at + 27:body])
    return last - skip


def db(x):
    return 20 * np.log10(max(1e-12, x))


clips = {}
worst, lengths = -999, True
for theme in ['dia', 'noche']:
    for file in sorted(os.listdir(os.path.join(REPO, 'assets/sounds', theme))):
        path = os.path.join(REPO, 'assets/sounds', theme, file)
        raw = subprocess.run([FFMPEG, '-v', 'error', '-c:a', 'libopus', '-i', path, '-f', 'f32le', '-ac', '2',
                              '-ar', '48000', '-'], capture_output=True, check=True).stdout
        theirs = np.frombuffer(raw, '<f4').reshape(-1, 2)
        name = f'{theme}-{file[:-4]}'
        mine = clips[name] = ours(name)
        same = len(mine) == len(theirs) == file_length(path)
        lengths = lengths and same
        if not same:
            print('    ', name, len(mine), len(theirs), file_length(path))
            continue
        off = np.abs(mine - theirs).max()
        worst = max(worst, db(off))
        level = db(np.sqrt((mine ** 2).mean())) - db(np.sqrt((theirs ** 2).mean()))
        if abs(level) > 0.001:
            check(name, False, f'level off by {level:.4f} dB')
check('length', lengths, f'{len(clips)} files, each as long as it says and as FFmpeg decodes it')
check('samples', worst < -90, f'the largest difference with FFmpeg is {worst:.1f} dB')

# The loops: one lap after another, joined at the sample. The largest step at the joint against
# those of the half second around it.
for name in [n for n in clips if 'acerca' in n]:
    clip, laps = clips[name], ours('vueltas-' + name)
    n = len(clip)
    want = np.resize(clip, laps.shape).copy() * 0.25
    rise = np.minimum(1, np.arange(1, len(laps) + 1) / 72000)[:, None]
    off = np.abs(laps - want * rise).max()
    steps = np.abs(np.diff(laps[n - 12000:n + 12000], axis=0)).max(axis=1)
    check('laps of ' + name, off < 1e-5 and steps[11999] < np.delete(steps, 11999).max(),
          f'off by {db(off):.1f} dB at most; the step at the joint is {steps[11999]:.5f}, the largest near it {np.delete(steps, 11999).max():.5f}')

# The theme changes 5 s in, and 3 s later "Acerca de Chrono" closes.
day, night = clips['dia-acerca-pulso'], clips['noche-acerca-pulso']
mix = ours('cambio-de-tema')
t = np.arange(1, len(mix) + 1)
fade = lambda start, length: np.clip((t - start) / length, 0, 1)[:, None]
a, b = 5 * 48000, 8 * 48000
from_ = int(a / len(day) * len(night))
want = np.zeros(mix.shape)
want += np.resize(day, mix.shape) * 0.25 * fade(0, 72000) * (1 - fade(a, 38400))
want[a:] += night[from_:from_ + len(mix) - a] * (0.25 * fade(a, 38400) * (1 - fade(b, 28800)))[a:]
off = np.abs(mix - want).max()
check('crossfade', off < 1e-5, f'at the same point of the tune ({a / len(day):.4f}), off by {db(off):.1f} dB')
check('end', not mix[b + 28800:].any(), 'silent 0.6 s after closing')

mix = ours('encimados')
want = np.zeros(mix.shape)
for name, at in [('dia-clic', 0), ('dia-favorito', 4800)]:
    c = clips[name][:len(mix) - at]
    want[at:at + len(c)] += c * 0.6
off = np.abs(mix - want).max()
check('two at once at 60 %', off < 1e-5, f'off by {db(off):.1f} dB')


def day_hash(day):  # src/lib/sounds.ts
    h = 2166136261
    for c in day:
        h = (h ^ ord(c)) * 16777619 & 0xffffffff
    h = (h ^ h >> 16) * 0x85ebca6b & 0xffffffff
    h = (h ^ h >> 13) * 0xc2b2ae35 & 0xffffffff
    return h ^ h >> 16


days = [line.split() for line in open(os.path.join(OUT, 'dias.txt'))]
right = all(tune == ['acerca-acuario', 'acerca-pulso'][day_hash(d) % 2] and
            start == ['inicio-cristal', 'inicio-burbujas', 'inicio-cuerda'][day_hash(d) % 3] for d, tune, start in days)
check('days', right, f'{len(days)} days have the tune and the startup sound of Chrono 1')
sys.exit(failed)
