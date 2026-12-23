# SPDX-License-Identifier: Apache-2.0
from srt import timed
from lab import run
from flf import frun
B={'nop':'','1':'ldr.n r1,[r4,#4]'}
fo={'':'','n':';nop','nn':';nop;nop','nnn':';nop;nop;nop','use1':';add.w r1,r1,#1','use2':';add.w r2,r2,#1','use2n':';add.w r2,r2,#1;nop'}
for a,b in ((0,4),(4,0),(4,8),(0,8),(0,12),(4,12),(4,4),(0,0),(8,4)):
    for k,v in fo.items(): B[f'{a},{b} {k}']=f'ldr.n r1,[r4,#{a}];ldr.n r2,[r4,#{b}]'+v
for k,v in fo.items(): B[f'n 4,8 {k}']='nop;ldr.n r1,[r4,#4];ldr.n r2,[r4,#8]'+v
for x in ((4,8,12),(4,8,16),(0,8,16),(0,8,4),(4,8,4),(0,4,8),(4,8,12,16),(0,8,16,24),(4,12,20,28),(0,4,8,12)):
    B['L '+','.join(map(str,x))]=';'.join(f'ldr.n r{1+i%2},[r4,#{o}]' for i,o in enumerate(x))
S=[]
for k,v in B.items():
    for m,a in (('i','0x9000'),('d','0x20001000')): S.append((f'{k}|{m}',timed('a',f'ldr r4,={a};nop',v)))
if __name__=='__main__':
    c=run(S,3); f=frun(S,3)
    for k in B:
        r=[]
        for m in 'id': r.append(f"{m} {c[k+'|'+m][2]:3} {f[k+'|'+m][2] if c[k+'|'+m][2]!=f[k+'|'+m][2] else '':3}")
        print(f'{k:16}',*r)
