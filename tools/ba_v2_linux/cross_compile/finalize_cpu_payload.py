#!/usr/bin/env python3
"""Create immutable input hashes, then copy into a verified EMPTY SD workspace."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

source, dest = map(Path, sys.argv[1:])
if dest != Path('/media/zjf/EXT/ba_workspace/ba_cpu_stage_20261027_001'):
    raise RuntimeError('Unexpected target workspace')
if not dest.is_dir() or any(dest.iterdir()):
    raise RuntimeError('Destination must exist and be empty; refusing overwrite')
target = subprocess.check_output(['findmnt', '-rn', '-S', '/dev/sdb2', '-o', 'TARGET'], universal_newlines=True).strip()
if target != '/media/zjf/EXT' or Path('/sys/class/block/sdb/size').read_text().strip() != '123473920':
    raise RuntimeError('SD mount/capacity changed')
props = subprocess.check_output(['udevadm', 'info', '--query=property', '--name=/dev/sdb'], universal_newlines=True)
if 'ID_SERIAL_SHORT=121220160204\n' not in props:
    raise RuntimeError('SD reader identity changed')
files, links = [], []
for base, dirs, names in os.walk(str(source), followlinks=False):
    for name in dirs + names:
        p = Path(base) / name
        rel = str(p.relative_to(source))
        if p.is_symlink():
            links.append(dict(path=rel, target=os.readlink(str(p))))
        elif p.is_file() and not rel.startswith('logs/') and rel != 'manifests/SHA256SUMS.txt':
            if '\n' in rel or '\r' in rel:
                raise RuntimeError('Unsupported filename')
            files.append((rel, p))
(source / 'manifests/symlinks.json').write_text(json.dumps(links, indent=2))
files.append(('manifests/symlinks.json', source / 'manifests/symlinks.json'))
lines = []
for rel, p in sorted(files):
    digest = hashlib.sha256()
    with p.open('rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            digest.update(chunk)
    lines.append(digest.hexdigest() + '  ' + rel + '\n')
(source / 'manifests/SHA256SUMS.txt').write_text(''.join(lines))
print('MANIFEST_READY regular_files={} symlinks={}'.format(len(files), len(links)), flush=True)
subprocess.check_call(['cp', '-a', str(source) + '/.', str(dest) + '/'])
print('SD_COPY_COMPLETE; verifying readback', flush=True)
with (source.parent / 'sd_sha256_check.log').open('w') as log:
    subprocess.check_call(['sha256sum', '-c', 'manifests/SHA256SUMS.txt'], cwd=str(dest), stdout=log, stderr=subprocess.STDOUT)
for link in links:
    if os.readlink(str(dest / link['path'])) != link['target']:
        raise RuntimeError('Symlink mismatch: ' + link['path'])
subprocess.check_call(['sync'])
print('SD_PAYLOAD_HASH_AND_SYMLINK_READBACK_PASS; workspace=' + str(dest), flush=True)
