#!/usr/bin/env python3
"""VM-side staging only. Requires sourced target SDK and an EMPTY payload path."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


def run(args, cwd=None):
    print('COMMAND: ' + ' '.join(shlex.quote(str(x)) for x in args), flush=True)
    subprocess.check_call([str(x) for x in args], cwd=str(cwd) if cwd else None)


def copy_tree(src, dest):
    shutil.copytree(str(src), str(dest), symlinks=True)


def main():
    repo, old, payload, support = map(Path, sys.argv[1:5])
    reuse = Path(sys.argv[5]) if len(sys.argv) == 6 else None
    cases = [p for p in (support / 'prepared_v2').iterdir() if p.is_dir() and (p / 'manifest.json').is_file()]
    if len(cases) != 16:
        raise RuntimeError('Support copy must finish before staging: expected 16 fixture manifests')
    if reuse and (reuse / 'src/Examples/Monocular/mono_tum.cc').read_bytes() != (repo / 'Examples/Monocular/mono_tum.cc').read_bytes():
        raise RuntimeError('Cannot reuse executable from a different example source')
    if payload.exists():
        raise RuntimeError('Payload path must be new')
    payload.mkdir()
    for d in ('bin', 'lib', 'tools', 'configs', 'vocabulary', 'datasets', 'data', 'logs', 'manifests'):
        (payload / d).mkdir()
    copy_tree(old / 'source', payload / 'src')
    current = repo / 'Examples/Monocular/mono_tum.cc'
    before = support / 'mono_tum.before.cc'
    original = old / 'source/Examples/Monocular/mono_tum.cc'
    if before.read_bytes().replace(b'\r\n', b'\n') != original.read_bytes().replace(b'\r\n', b'\n'):
        raise RuntimeError('Current example before headless patch differs from successful CPU build; inspect first')
    shutil.copy2(str(current), str(payload / 'src/Examples/Monocular/mono_tum.cc'))
    for name in ('libORB_SLAM3.so', 'libg2o.so', 'libDBoW2.so'):
        shutil.copy2(str(old / 'build/lib' / name), str(payload / 'lib' / name))
    sdk = Path(os.environ['SDKTARGETSYSROOT'])
    origins = []
    for name in ('libpangolin.so', 'libboost_serialization.so.1.71.0', 'libGLEW.so.2.1'):
        src = sdk / 'usr/lib' / name
        shutil.copy2(str(src.resolve()), str(payload / 'lib' / name))
        origins.append(dict(name=name, source=str(src.resolve()), sha256=hashlib.sha256(src.read_bytes()).hexdigest()))
    commands = json.loads((old / 'build/compile_commands.json').read_text())
    entry = next(e for e in commands if e['file'].endswith('/Examples/Monocular/mono_tum.cc'))
    argv = shlex.split(entry['command'])
    obj = payload.parent / 'mono_tum.headless.o'
    argv = [a.replace(str(old / 'source'), str(payload / 'src')) for a in argv]
    argv[argv.index('-o') + 1] = str(obj)
    if any('G2O_BA_V2_FPGA' in a or 'G2O_USE_SCHUR_FPGA' in a for a in argv):
        raise RuntimeError('FPGA macro in CPU example compile')
    if not reuse:
        run(argv, old / 'build')
    link = shlex.split((old / 'build/CMakeFiles/mono_tum.dir/link.txt').read_text())
    for i, arg in enumerate(link):
        if arg.endswith('mono_tum.cc.o'):
            link[i] = str(obj)
        elif arg.startswith('lib/') and arg.endswith('.so'):
            link[i] = str(payload / arg)
        elif arg.startswith('-Wl,-rpath,'):
            link[i] = '-Wl,-rpath,$ORIGIN/../lib'
    link[link.index('-o') + 1] = str(payload / 'bin/mono_tum')
    link.append('-Wl,--enable-new-dtags')
    if reuse:
        shutil.copy2(str(reuse / 'bin/mono_tum'), str(payload / 'bin/mono_tum'))
    else:
        run(link, old / 'build')
    (payload / 'bin/mono_tum').chmod(0o755)
    compiler = shlex.split(os.environ['CXX'])
    fixture_args = compiler + shlex.split(os.environ.get('CPPFLAGS', '')) + ['-std=c++11', '-O1', '-g1', '-pthread',
        str(repo / 'tools/ba_v2_linux/fixture.cpp'), str(repo / 'Thirdparty/g2o/g2o/core/ba_v2/core.cpp'),
        str(repo / 'Thirdparty/g2o/g2o/core/ba_v2/linux_transport.cpp')] + shlex.split(os.environ.get('LDFLAGS', '')) + ['-o', str(payload / 'bin/ba_v2_fixture')]
    if reuse:
        shutil.copy2(str(reuse / 'bin/ba_v2_fixture'), str(payload / 'bin/ba_v2_fixture'))
    else:
        run(fixture_args)
    for binary in list((payload / 'bin').iterdir()) + list((payload / 'lib').iterdir()):
        info = subprocess.check_output(['readelf', '-h', str(binary)], universal_newlines=True)
        if 'AArch64' not in info:
            raise RuntimeError('Wrong ELF architecture: ' + str(binary))
        (payload / 'manifests' / (binary.name + '.elf.txt')).write_text(info)
        dynamic = subprocess.check_output(['readelf', '-d', str(binary)], universal_newlines=True)
        (payload / 'manifests' / (binary.name + '.dynamic.txt')).write_text(dynamic)
    (payload / 'manifests/runtime_library_origins.json').write_text(json.dumps(origins, indent=2))
    if reuse:
        shutil.copy2(str(reuse / 'manifests/example_compile_and_link.json'), str(payload / 'manifests/example_compile_and_link.json'))
        (payload / 'manifests/reused_compiled_artifacts.json').write_text(json.dumps(dict(source_payload=str(reuse), note='Compilation succeeded; prior preparation stopped during fixture copying. Executables reused without rebuilding.'), indent=2))
    else:
        (payload / 'manifests/example_compile_and_link.json').write_text(json.dumps(dict(compile=argv, link=link, fixture=fixture_args), indent=2))
    shutil.copy2(str(old / 'build/CMakeCache.txt'), str(payload / 'manifests/original_cpu_CMakeCache.txt'))
    shutil.copy2(str(old / 'result.txt'), str(payload / 'manifests/original_cpu_build_result.txt'))
    copy_tree(repo / 'tools/ba_v2_linux', payload / 'tools/ba_v2_linux')
    copy_tree(repo / 'Thirdparty/g2o/g2o/core/ba_v2', payload / 'src/Thirdparty/g2o/g2o/core/ba_v2_current_transport')
    copy_tree(support / 'docs', payload / 'docs')
    copy_tree(support / 'prepared_v2', payload / 'fixtures/prepared_v2')
    records = repo / 'Data/BA_capture_20261026_220557_zE8Wjk/records'
    capture_dest = payload / 'fixtures/captures'
    capture_dest.mkdir()
    names = []
    for case in sorted((payload / 'fixtures/prepared_v2').iterdir()):
        if not case.is_dir() or not (case / 'manifest.json').exists():
            continue
        m = json.loads((case / 'manifest.json').read_text())
        name = m['input_capture']
        if Path(name).name != name:
            raise RuntimeError('Invalid capture basename')
        solution = name.replace('.input.baf64', '.solution.baf64')
        for f in (name, solution):
            shutil.copy2(str(records / f), str(capture_dest / f))
        names.append(dict(input=name, solution=solution, prepared_case=case.name))
    if len(names) != 16:
        raise RuntimeError('Expected exact 16 real fixtures')
    (payload / 'fixtures/cases.json').write_text(json.dumps(names, indent=2))
    with (payload / 'fixtures/cases.tsv').open('w') as f:
        for row in names:
            f.write(row['input'] + '\t' + row['solution'] + '\n')
    shutil.copy2(str(repo / 'Vocabulary/ORBvoc.txt'), str(payload / 'vocabulary/ORBvoc.txt'))
    shutil.copy2(str(repo / 'Examples/Monocular/TUM1.yaml'), str(payload / 'configs/TUM1.yaml'))
    sequence = 'rgbd_dataset_freiburg1_xyz'
    copy_tree(repo / 'Datasets' / sequence, payload / 'datasets' / sequence)
    subset = payload / 'data/tum_mono_smoke_120'
    subset.mkdir()
    rows = (payload / 'datasets' / sequence / 'rgb.txt').read_text().splitlines()
    headers = [row for row in rows if row.startswith('#')]
    frames = [row for row in rows if row.strip() and not row.startswith('#')]
    if len(frames) < 120:
        raise RuntimeError('Sequence shorter than 120 frames')
    for row in frames:
        fields = row.split()
        if len(fields) != 2 or not (payload / 'datasets' / sequence / fields[1]).is_file():
            raise RuntimeError('Missing RGB frame: ' + row)
    (subset / 'rgb.txt').write_text('\n'.join(headers + frames[:120]) + '\n')
    (subset / 'rgb').symlink_to('../../datasets/' + sequence + '/rgb')
    (payload / 'manifests/data_counts.json').write_text(json.dumps(dict(full_rgb_frames=len(frames), smoke_rgb_frames=120), indent=2))
    (payload / 'PREPARATION_STATUS.txt').write_text('FILES_PREPARED_ONLY\nCPU_LIBRARIES_REUSED_FROM_SUCCESSFUL_CROSS_BUILD\nHEADLESS_EXAMPLE_AND_LINUX_FIXTURE_CROSS_COMPILED\nNO_BOARD_RUNTIME_OR_LINUX_FPGA_VALIDATION_PERFORMED\n')
    print('PAYLOAD_PREPARED ' + str(payload), flush=True)


if __name__ == '__main__':
    main()
