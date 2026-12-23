# SPDX-License-Identifier: Apache-2.0
from lab import run
from flf import frun
no=lambda k:'nop;'*k
S=[]
V={'priv ldr,str':'ldr.w r5,[r0];str.w r5,[r6];','priv ldr':'ldr.w r5,[r0];nop.w;','dtcm ldr,str':'ldr.w r5,[r6,#8];str.w r5,[r6];','priv ldr.n,str.n':'ldr r5,[r0];str r5,[r6];','priv ldr,str4':'ldr.w r5,[r0];str.w r4,[r6];','str,priv ldr':'str.w r4,[r6];ldr.w r5,[r0];','priv ldr,ldr':'ldr.w r5,[r0];ldr.w r4,[r6];','priv ldr,add':'ldr.w r5,[r0];add.w r4,r4,#1;'}
N=range(0,10)
def T(v,n,k,al=0): return f'movs r7,#{k}; b.w 1f; .balign 8; {no(al)} 1: {V[v]} subs r7,#1; {no(n)} bne.w 1b; nop;nop;nop;nop'
for v in V:
    for n in N:
        for k in (20,40): S.append((f'{v}|{n}|{k}',T(v,n,k)))
r=run(S,3); f=frun(S,3)
for v in V:
    p=lambda x:[(x[f'{v}|{n}|40'][2]-x[f'{v}|{n}|20'][2])/20 for n in N]
    a,b=p(r),p(f); print(f'{v:18} chip {a}','' if a==b else f'\n{"":18} fluf {b}')
