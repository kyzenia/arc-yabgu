# Runs the test driver (tests/driver.c) in its "scan" mode: it encrypts a
# file with the engine, then waits for enter. Meanwhile this searches the
# whole memory of the process for the seed and key as typed. Linux only.
# (stdbuf makes it print without waiting, as it does in a terminal.)
# Usage: memscan.py driver file seed key   (exit 0: not found, 1: found, 2: couldn't look)
import os, re, subprocess, sys, time
yb, fname, seed, key = sys.argv[1:5]
p = subprocess.Popen(["stdbuf", "-o0", yb, "scan", fname], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
p.stdin.write(f"{seed}\n{key}\n".encode()); p.stdin.flush()
out = b''
while b'press enter' not in out:
    c = p.stdout.read(1)
    if not c: sys.exit(2)
    out += c
time.sleep(0.2)
found = []
try:
    maps = open(f'/proc/{p.pid}/maps').read().splitlines()
    mem = open(f'/proc/{p.pid}/mem', 'rb', 0)
    for line in maps:
        m = re.match(r'([0-9a-f]+)-([0-9a-f]+) r', line)
        if not m: continue
        a, b = int(m.group(1), 16), int(m.group(2), 16)
        try:
            mem.seek(a); data = mem.read(b - a)
        except OSError:
            continue
        for name, s in (('seed', seed), ('key', key)):
            if s.encode() in data: found.append(name + ' in ' + line)
except (PermissionError, FileNotFoundError):   # no /proc (macOS) or not allowed
    p.stdin.write(b"\n"); p.stdin.close(); p.wait(); sys.exit(2)
p.stdin.write(b"\n"); p.stdin.close(); p.wait()
print('\n'.join(found) if found else 'nothing found')
sys.exit(1 if found else 0)
