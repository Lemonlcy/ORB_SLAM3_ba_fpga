#!/usr/bin/env python3
"""Diagnostic replay only. Never loads hardware/modules or submits ORB increments."""
import argparse,hashlib,json,math,os,pathlib,re,struct,subprocess,time

def main():
    p=argparse.ArgumentParser();p.add_argument('runtime');p.add_argument('receipt');p.add_argument('output');p.add_argument('--chunks',default='736');a=p.parse_args()
    d=pathlib.Path(a.runtime).resolve();out=pathlib.Path(a.output);out.mkdir(exist_ok=False)
    receipt=dict(line.split('=',1) for line in pathlib.Path(a.receipt).read_text().splitlines() if '=' in line)
    assert receipt.get('candidate')=='005' and receipt.get('controlled_boot_confirmed')=='yes'
    assert receipt.get('bit_sha256')=='1fb2650b61819dcf759251f444c634c94560a39a8e5a6d987ca78a6689f0fd55'
    env=os.environ.copy();env['LD_LIBRARY_PATH']=str(d/'lib');env['ORB_BA_V2_COMBINED_SUBMIT']='0'
    rows=[]
    def run(cmd,name,timeout=600):
        start=time.monotonic()
        r=subprocess.run([str(x) for x in cmd],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,env=env,timeout=timeout)
        (out/(name+'.log')).write_bytes(r.stdout)
        (out/(name+'.command.json')).write_text(json.dumps({'argv':[str(x) for x in cmd],'exit_status':r.returncode,'elapsed_s':time.monotonic()-start}))
        return r
    def irq():return ''.join(x for x in pathlib.Path('/proc/interrupts').read_text().splitlines(True) if 'ba_v2' in x)
    def words(path):return [int(x,16) for x in path.read_text().split()]
    for mode in ['probe','features','scratch','exclusive','bounds','irq']:
        assert run([d/'bin/driver_check',mode,'/dev/ba_v2'],'driver_'+mode).returncode==0
    for case in json.loads((d/'fixtures/cases.json').read_text()):
        f=d/'fixtures'/case['name'];assert hashlib.sha256((f/'input.baf64').read_bytes()).hexdigest()==case['input_sha256']
        packed=out/(case['name']+'.records.hex')
        assert run([d/'bin/ba_v2_fixture','pack',f/'input.baf64',packed],case['name']+'_pack').returncode==0
        assert words(packed)==words(f/'records.hex'), 'Typed record mismatch against baremetal prepared stream'
        for chunk in [int(x) for x in a.chunks.split(',')]:
            assert chunk in [1,13,127,736]
            name=case['name']+'_chunk'+str(chunk);output=out/(name+'.hex');before=irq()
            r=run([d/'bin/ba_v2_fixture','device',f/'input.baf64',f/'solution.baf64','/dev/ba_v2',output,'metrics',1,chunk],name)
            row={'case':case['name'],'chunk':chunk,'exit_status':r.returncode,'irq_before':before,'irq_after':irq(),'input_sha256':case['input_sha256'],'M':case['M'],'N':case['N'],'E':case['E']}
            text=r.stdout.decode('utf-8',errors='replace')
            for key in ['residual','transfer_and_pl_ms','max_abs_vs_cpu']:
                found=re.search(r'\b'+key+r'=([^\s]+)',text)
                if found:row[key]=float(found.group(1))
            assert run([d/'bin/driver_check','probe','/dev/ba_v2'],name+'_status').returncode==0
            if r.returncode==0:
                w=words(output);gold=words(f/'baremetal.hex');assert len(w)==6*case['M']+3*case['N']
                row['baremetal_mismatches']=sum(x!=y for x,y in zip(w,gold))+abs(len(w)-len(gold))
                x=[struct.unpack('<f',struct.pack('<I',v))[0] for v in w];assert all(math.isfinite(v) for v in x)
                raw=(f/'solution.baf64').read_bytes();cpu=struct.unpack_from('<%dd'%len(x),raw,32)
                row['max_abs_vs_cpu']=max(abs(v-c) for v,c in zip(x,cpu))
                # Near-zero reference components use an explicit denominator floor.
                row['max_rel_vs_cpu_floor_1e-12']=max(abs(v-c)/max(abs(c),1e-12) for v,c in zip(x,cpu))
            rows.append(row);(out/'results.json').write_text(json.dumps(rows,indent=2))
            assert r.returncode==0 and row['baremetal_mismatches']==0, 'Replay failed; results preserved'
    before=irq();time.sleep(2);assert irq()==before,'Idle IRQ changed'
    (out/'FUNCTIONAL_REPLAY_COMPLETE.txt').write_text('All requested cases/chunks matched baremetal. Formal numerical acceptance, recovery suite and ORB runs are separate.\n')

if __name__=='__main__':main()
