#!/usr/bin/env python3
"""Exact synthetic fixtures, not captured ORB data or prior v2 board results."""
import json,struct,zlib,os,sys
root=sys.argv[1]
os.makedirs(root)
def save(name,data):
    with open(os.path.join(root,name),'xb') as f:
        f.write(data+struct.pack('<I',zlib.crc32(data)&0xffffffff))
def doubles(a):return struct.pack('<%dd'%len(a),*a)
rows=[]
for name,n in [('n0_m1',0),('d0_n1',1),('block_exact240',78),('block_tail243',79)]:
    seq=0xc0040000+n
    a=b'BAFP64I\0'+struct.pack('<IIQIIIIdII',1,0x01020304,seq,1,n,0,1,1.0,6,3*n)
    a+=struct.pack('<%di'%(1+n),*list(range(1+n)))
    a+=doubles([1.,2.,3.,4.,5.,6.])
    # With scale=14, diag=4 has an exactly representable sqrt. Diag=2
    # introduced ordinary FP32 sqrt rounding and was not a bitwise golden.
    a+=struct.pack('<II',0,0)+doubles([4. if r==c else 0. for c in range(6) for r in range(6)])
    for _ in range(n):
        a+=struct.pack('<I',0)+doubles([4. if r==c else 0. for c in range(3) for r in range(3)])+doubles([1.,2.,3.])
    x=[.25,.5,.75,1.,1.25,1.5]+[.25,.5,.75]*n
    b=b'BAFP64O\0'+struct.pack('<IIQII',1,0x01020304,seq,1,len(x))+doubles(x)
    save(name+'.input.baf64',a);save(name+'.solution.baf64',b)
    with open(os.path.join(root,name+'.expected.hex'),'x',newline='\n') as f:
        for v in x:f.write('%08x\n'%struct.unpack('<I',struct.pack('<f',v))[0])
    rows.append({'name':name,'M':1,'N':n,'E':0,'U':1,'output_words':len(x),'output_blocks':(len(x)+239)//240,'reference':'exact synthetic diagonal system; not a v2 board measurement'})
with open(os.path.join(root,'manifest.json'),'x') as f:json.dump(rows,f,indent=2)
print('SYNTHETIC_FIXTURES_PREPARED_ONLY',len(rows))
