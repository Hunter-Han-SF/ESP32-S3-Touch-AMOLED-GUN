"""Syntax-check firmware/main sources with the real target compiler.

Takes each file's entry from firmware/build/compile_commands.json, drops the
`-o ...` part and adds `-fsyntax-only -Werror`.
"""
import json
import shlex
import subprocess
import sys

BUILD = r"C:\Git\ESP32-S3-Touch-AMOLED-GUN\firmware\build"
TARGETS = sys.argv[1:] or ["ui_app.c", "exhibit_state.c", "ui_fonts.c"]

failed = False
for name in TARGETS:
    entries = json.load(open(BUILD + "/compile_commands.json", encoding="utf-8"))
    entry = next(e for e in entries if e["file"].replace("\\", "/").endswith("/main/" + name))
    args = shlex.split(entry["command"], posix=False)
    result = []
    skip = False
    for arg in args:
        if skip:
            skip = False
            continue
        if arg == "-o":
            skip = True
            continue
        # compile_commands.json escapes quotes for the shell (\"v5.5.3\");
        # pass plain quoted values so gcc sees a balanced define.
        if arg.startswith("-D") and "\\\"" in arg:
            arg = arg.replace("\\\"", "\"")
        result.append(arg)
    result += ["-fsyntax-only", "-Werror"]
    print("==>", name)
    run = subprocess.run(result, cwd=entry["directory"], capture_output=True, text=True, errors="replace")
    print("exit", run.returncode)
    tail = (run.stdout + run.stderr).strip()
    if tail:
        print(tail[-4000:])
    failed = failed or run.returncode != 0
sys.exit(1 if failed else 0)
