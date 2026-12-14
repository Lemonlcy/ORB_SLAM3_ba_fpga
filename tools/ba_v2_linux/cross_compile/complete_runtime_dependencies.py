#!/usr/bin/env python3
"""Fill missing runtime libraries; read mounted target/SDK, write only new bundle.
No target ELF is executed. Root-provided libraries still require board ldd tests.
"""
import os,re,json,shutil,subprocess,sys,hashlib
from pathlib import Path
bundle,target,sdk=map(Path,sys.argv[1:])
def resolve(root,path):
    for _ in range(32):
        if not path.is_symlink():return path
        link=os.readlink(str(path))
        path=root/link.lstrip('/') if link.startswith('/') else Path(os.path.normpath(str(path.parent/link)))
    raise RuntimeError('symlink loop: '+str(path))
def locate(root,name):
    for sub in ('lib','usr/lib','usr/local/lib','lib/aarch64-linux-gnu','usr/lib/aarch64-linux-gnu'):
        p=resolve(root,root/sub/name)
        if p.is_file():return p
    return None
queue=list((bundle/'bin').iterdir())+list((bundle/'lib').iterdir())
seen=set();records=[];copied=[]
while queue:
    p=queue.pop(0)
    if str(p) in seen:continue
    seen.add(str(p))
    header=subprocess.check_output(['readelf','-h',str(p)],universal_newlines=True)
    if 'AArch64' not in header:raise RuntimeError('Wrong architecture: '+str(p))
    dynamic=subprocess.check_output(['readelf','-d',str(p)],universal_newlines=True)
    edges=[]
    for name in re.findall(r'\(NEEDED\).*?\[([^]]+)\]',dynamic):
        dest=bundle/'lib'/name
        source=dest if dest.is_file() else locate(target,name)
        if source is None:
            source=locate(sdk,name)
            if source is None:
                fallback=target/'ba_workspace/ba_cpu_stage_20261027_001/lib'/name
                source=resolve(target,fallback)
                if not source.is_file():raise RuntimeError('Unresolved '+name+' for '+str(p))
            if dest.exists() or dest.is_symlink():raise RuntimeError('Refusing overwrite '+str(dest))
            with source.open('rb') as src,dest.open('xb') as out:shutil.copyfileobj(src,out)
            os.chmod(str(dest),0o644)
            copied.append({'name':name,'source':str(source),'sha256':hashlib.sha256(dest.read_bytes()).hexdigest()})
            source=dest
        edges.append({'needed':name,'resolved':str(source)});queue.append(source)
    records.append({'elf':str(p),'dependencies':edges})
report={'static_only':True,'aarch64_elfs':len(seen),'copied_missing_libraries':copied,'records':records,'board_loader_test':'NOT_RUN'}
with (bundle/'provenance/dependencies.json').open('x') as f:json.dump(report,f,indent=2)
print('STATIC_DEPENDENCY_CLOSURE_PASS elfs={} copied={} board_loader_pending'.format(len(seen),len(copied)))
