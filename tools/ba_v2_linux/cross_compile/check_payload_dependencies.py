#!/usr/bin/env python3
"""Static AArch64 ELF/NEEDED inventory against mounted target root; no execution."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys


payload, root = map(Path, sys.argv[1:])
index = {}
for directory in (root / 'lib', root / 'usr/lib', root / 'usr/local/lib'):
    if directory.is_dir():
        for base, dirs, files in os.walk(str(directory), followlinks=False):
            for name in files:
                if '.so' in name:
                    index.setdefault(name, []).append(Path(base) / name)


def target_resolve(path):
    for _ in range(20):
        if not path.is_symlink():
            return path
        link = os.readlink(str(path))
        path = root / link.lstrip('/') if link.startswith('/') else Path(os.path.normpath(str(path.parent / link)))
    raise RuntimeError('symlink loop: ' + str(path))


queue = list((payload / 'bin').iterdir()) + list((payload / 'lib').iterdir())
seen, results, missing, wrong_arch = set(), [], [], []
while queue:
    current = queue.pop(0)
    current = target_resolve(current)
    if str(current) in seen:
        continue
    seen.add(str(current))
    header = subprocess.check_output(['readelf', '-h', str(current)], universal_newlines=True)
    if 'AArch64' not in header:
        wrong_arch.append(str(current))
    dynamic = subprocess.check_output(['readelf', '-d', str(current)], universal_newlines=True)
    needed = re.findall(r'\(NEEDED\).*?\[([^]]+)\]', dynamic)
    edges = []
    for name in needed:
        candidates = [payload / 'lib' / name, root / 'lib' / name, root / 'usr/lib' / name] + index.get(name, [])
        found = None
        for candidate in candidates:
            resolved = target_resolve(candidate)
            if resolved.is_file():
                found = resolved
                break
        if found is None:
            missing.append(dict(requester=str(current), needed=name))
        else:
            queue.append(found)
        edges.append(dict(needed=name, found=str(found) if found else None))
    results.append(dict(elf=str(current), dependencies=edges))
report = dict(static_only=True, board_loader_test_required=True, checked_elfs=len(seen), missing=missing,
              wrong_architecture=wrong_arch, results=results)
print(json.dumps(report, indent=2))
sys.exit(1 if missing or wrong_arch else 0)
