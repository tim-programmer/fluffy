# SPDX-License-Identifier: Apache-2.0
# a line is made to go, by a store to DTCM or to AXI SRAM; n NOPs later another store to it, to a doubleword it had or not. Does that wait or go too? A load of it 30 NOPs later tells
from mt import *
import sys
C=[]; no=lambda k:'nop;'*k; sw=lambda *o:''.join(f'str.w r1,[r7,#{x}];' for x in o); D='str.w r2,[r12,#4];'
# (how it is filled, what makes it go, where the later store goes)
P={'dt had':(sw(0,8,16)+sw(20),D,4),'dt new':(sw(0,8,16)+sw(20),D,24),'dt2 had':(sw(0,8,16)+sw(20),D*2,4),'ax had':(sw(0,8,16,24),sw(0),4),'ax same':(sw(0,8,16,24),sw(0),0),
   'ot had':(sw(0,8,16)+sw(20),sw(64),4),'ot new':(sw(0,8,16)+sw(20),sw(64),24),'4dt had':(sw(0,8,16,24),D,4),'4ot had':(sw(0,8,16,24),sw(64),4)}
NN=(0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,40)
for p,(a_,m,w) in P.items():
    for l in ((4,8,12,16) if fastrun.AX() else (10,)):
        for n in NN: C.append(case((p,l,n),a_+m+no(n)+f'str.w r1,[r7,#{w}];'+no(30)+f'ldr.w r5,[r7,#{w}];','axi',0,lead=l,setup='ldr.w r12,=0x2000a800;'))
if __name__=='__main__':
    a,f=measure(C,'c4')
    if 'dry' in sys.argv: a=f
    d={k:g(f[k])-g(a[k]) for k in a}
    print('exact',sum(v==0 for v in d.values()),'of',len(d),'error',sum(map(abs,d.values())),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    if 'q' not in sys.argv:
        for r in dict.fromkeys(k[:2] for k in a): print(f'{r[0]:8}{r[1]:2}',' '.join(f'{g(a[r+(n,)])-n//2:3}{d[r+(n,)] or ".":>3}' for n in NN))
