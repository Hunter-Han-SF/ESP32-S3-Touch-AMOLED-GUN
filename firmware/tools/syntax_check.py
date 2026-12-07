"""Compile firmware sources with the configured target compiler without linking.

    python -I firmware/tools/syntax_check.py board_audio.c display_capture.c

Uses the flags recorded in firmware/build/compile_commands.json, so run it after
`idf.ps1 reconfigure`. Exits non-zero if any file fails.
"""

import json
import subprocess
import sys
from pathlib import Path

FIRMWARE = Path(__file__).resolve().parents[1]


def tokenize(command):
    """Split a Windows command line the way the C runtime does."""
    args, current, quoted, i = [], [], False, 0
    while i < len(command):
        ch = command[i]
        if ch == '"':
            quoted = not quoted
            i += 1
        elif ch == '\\':
            end = i
            while end < len(command) and command[end] == '\\':
                end += 1
            count = end - i
            if end < len(command) and command[end] == '"':
                current.append('\\' * (count // 2))
                if count % 2:
                    current.append('"')
                    end += 1
            else:
                current.append('\\' * count)
            i = end
        elif ch.isspace() and not quoted:
            if current:
                args.append(''.join(current))
                current = []
            i += 1
        else:
            current.append(ch)
            i += 1
    if current:
        args.append(''.join(current))
    return args


def main(names):
    commands = json.loads((FIRMWARE / 'build' / 'compile_commands.json').read_text(encoding='utf-8'))
    by_name = {Path(entry['file']).name: entry for entry in commands}
    failed = []
    for name in names:
        source = FIRMWARE / 'main' / name
        entry = by_name.get(name) or by_name['app_main.c']
        # The recorded command is: compiler, options, "-o object", "-c source".
        options = tokenize(entry['command'].split(' -o ')[0])
        result = subprocess.run(options + ['-fsyntax-only', str(source)], cwd=entry['directory'],
                                capture_output=True, text=True)
        print(f'{name}: {"ok" if result.returncode == 0 else "FAILED"}')
        if result.returncode:
            failed.append(name)
            print(result.stderr)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
