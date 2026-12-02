"""Build one looping SF2 tone and exercise the public ABI against Cargo's cdylib."""
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def chunk(tag, data):
    return tag + struct.pack('<I', len(data)) + data + bytes(len(data) % 2)


def tone_bank():
    info = chunk(b'LIST', b'INFO' + chunk(b'ifil', struct.pack('<HH', 2, 1)) +
                 chunk(b'isng', b'EMU8000\0') + chunk(b'INAM', b'Tone\0'))
    tone = [round(20000 * math.sin(i * math.tau / 64)) for i in range(256)]
    samples = chunk(b'LIST', b'sdta' + chunk(b'smpl', struct.pack('<256h', *tone) + bytes(46 * 2)))
    # One preset -> one instrument -> one mono sample. The sample loops until
    # note-off, with a 1/8 second release (-3600 timecents).
    pdta = b''.join([
        chunk(b'phdr', b''.join(struct.pack('<20sHHHIII', name, 0, 0, bag, 0, 0, 0)
                                for name, bag in [(b'Tone', 0), (b'EOP', 1)])),
        chunk(b'pbag', struct.pack('<4H', 0, 0, 1, 0)),
        chunk(b'pmod', bytes(10)),
        chunk(b'pgen', struct.pack('<4H', 41, 0, 0, 0)),
        chunk(b'inst', struct.pack('<20sH20sH', b'Tone', 0, b'EOI', 1)),
        chunk(b'ibag', struct.pack('<4H', 0, 0, 3, 0)),
        chunk(b'imod', bytes(10)),
        chunk(b'igen', struct.pack('<8h', 38, -3600, 54, 1, 53, 0, 0, 0)),
        chunk(b'shdr', struct.pack('<20sIIIIIBbHH', b'Sine', 0, 256, 64, 192, 24000, 60, 0, 0, 1)
              + struct.pack('<20sIIIIIBbHH', b'EOS', 0, 0, 0, 0, 0, 0, 0, 0, 1)),
    ])
    return chunk(b'RIFF', b'sfbk' + info + samples + chunk(b'LIST', b'pdta' + pdta))


def main():
    # Cargo reports the real library path even with per-unit build directories.
    build = subprocess.run([sys.argv[1], 'build', '--offline', '--locked', '-p', 'umeshu-midi',
                            '--profile', sys.argv[2], '--message-format=json-render-diagnostics'], stdout=subprocess.PIPE,
                           text=True, check=True)
    messages = (json.loads(line) for line in build.stdout.splitlines())
    library, = (Path(path) for msg in messages if msg.get('target', {}).get('name') == 'umeshu_midi'
                for path in msg.get('filenames', []) if path.endswith(('.so', '.dylib')))
    with tempfile.TemporaryDirectory(prefix='umeshu-midi-') as scratch:
        directory = Path(scratch)
        bank = directory / 'tone.sf2'
        bank.write_bytes(tone_bank())
        alias = directory / 'alias.sf2'
        alias.symlink_to(bank)
        executable = directory / 'c_abi'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pthread',
                        '-Iinclude', 'tests/c_abi.c', library, '-lm', '-o', executable], check=True)
        search_path = 'DYLD_LIBRARY_PATH' if sys.platform == 'darwin' else 'LD_LIBRARY_PATH'
        env = dict(os.environ, **{search_path: str(library.parent)})
        subprocess.run([executable, bank, alias], env=env, timeout=60, check=True)


if __name__ == '__main__':
    main()
