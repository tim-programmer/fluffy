# SPDX-License-Identifier: Apache-2.0
# when each sample of batch.S from nop2 to nop32 starts, with the results in AXI SRAM or DTCM, and the store after nop4 j NOPs later: what the writes cost each line
from mt import *
import sys
from c5 import Q,smp,ST
J=(0,2,4,6); C=[]; KS=range(28,34)
def body(s0,j,k,p):
    pre='mov r10,r4; mov r11,r6; mov r6,r9; str r6,[r6]; mov r12,r7; movs r2,#1; movs r4,#2; movs r5,#3;'; b=pre
    for i in range(s0,k+1):
        q=('',p) if i==30 else Q[i]
        b+=smp(q)
        if i<k: b+='subs r3,r3,r1;'+('nop;'*j if i==29 else '')+'str r3,[r12],#4;'
    return b
for s0 in (16,22,24):
    for p,x in (('n8','nop;'*8),('w4','nop.w;'*4)):
        for j in J:
            for k in KS:
                for m in ('axi','dtcm'): C.append(case((s0,p,j,k,m),body(s0,j,k,x)+'mov r3,r1; mov r4,r10; mov lr,r3; mov r6,r11;',m,4*s0,setup='ldr.w r9,=0x2000a000;',size=1900 if s0==16 else 1100))
C=[(k,b.replace('mov lr,r3; mov r6,r11; ldr.w lr,[r0];','mov lr,r3; mov r6,r11;').replace('mov lr,r3; mov r6,r11;  ldr.w lr,[r0];','mov lr,r3; mov r6,r11;'),z) for k,b,z in C]
assert all('mov lr,r3; mov r6,r11; ldr.w lr' not in b and b.count('ldr.w lr,[r0]')==0 for _,b,_ in C),C[0][1][-400:]
if __name__=='__main__':
    a,f=measure(C,'c6')
    if 'dry' in sys.argv: a=f
    d={k:g(f[k])-g(a[k]) for k in a}
    print('exact',sum(v==0 for v in d.values()),'of',len(d),'error',sum(map(abs,d.values())),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    if 'q' not in sys.argv:
        print('cost of the writes before the start of samples',*[Q[k][0] for k in KS],'| board, model, then error with DTCM')
        for s0 in (16,22,24):
            for p in ('n8','w4'):
                for j in J:
                    c=lambda t:' '.join(f"{g(t[s0,p,j,k,'axi'])-g(t[s0,p,j,k,'dtcm']):3}" for k in KS)
                    print(s0,p,j,'|',c(a),'|',c(f),'|',' '.join(f"{d[s0,p,j,k,'dtcm'] or '.':>3}" for k in KS),'|',' '.join(f"{g(a[s0,p,j,k,'dtcm']):3}" for k in KS))
