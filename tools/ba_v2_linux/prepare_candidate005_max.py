#!/usr/bin/env python3
"""Maximum capacity, zero RHS; transport/control diagnostic, not numerical stress."""
import pathlib,struct,zlib,json,sys
d=pathlib.Path(sys.argv[1]);d.mkdir(exist_ok=False)
m,n,e,u=64,4096,32768,2080;seq=0xc005ffff
def doubles(v):return struct.pack('<%dd'%len(v),*v)
b=bytearray(b'BAFP64I\0'+struct.pack('<IIQIIIIdII',1,0x01020304,seq,m,n,e,u,0.,6*m,3*n))
b+=struct.pack('<%di'%(m+n),*range(m+n))+doubles([0.]*(6*m))
for i in range(m):
 for j in range(i,m):b+=struct.pack('<II',i,j)+doubles([4. if i==j and r==c else 0. for c in range(6) for r in range(6)])
for k in range(n):
 b+=struct.pack('<I',8)+doubles([4. if r==c else 0. for c in range(3) for r in range(3)])+doubles([0.]*3)
 for pose in sorted((k+j)%m for j in range(8)):b+=struct.pack('<I',pose)+doubles([0.]*18)
count=6*m+3*n;s=b'BAFP64O\0'+struct.pack('<IIQII',1,0x01020304,seq,1,count)+doubles([0.]*count)
for name,blob in [('input',b),('solution',s)]: (d/(name+'.baf64')).write_bytes(blob+struct.pack('<I',zlib.crc32(blob)&0xffffffff))
(d/'expected.hex').write_bytes(b'00000000\n'*count)
(d/'manifest.json').write_text(json.dumps({'M':m,'N':n,'E':e,'U':u,'output_words':count,'output_blocks':(count+239)//240,'classification':'NEW_ZERO_RHS_CAPACITY_DIAGNOSTIC_NOT_ARBITRARY_NUMERICAL_ACCEPTANCE'},indent=2))
