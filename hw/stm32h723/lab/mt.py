# SPDX-License-Identifier: Apache-2.0
# mt.py: multi-register transfers. Case(key, body, base, sp=False): r7 (or sp) points at `base`; cycles of body between two reads of CYCCNT
import fastrun,sys,os
from collections import Counter
D={'dtcm':0x2000a000,'axi':0x2401d400}
RL=['r1','r2','r3','r5','r9','r10','r11','r12']
def regs(n): return '{'+','.join(RL[:n])+'}'
N=[0]
def case(key,body,mem='axi',off=0,sp=False,setup='',lead=10,size=None):
    N[0]+=1; u=f'm{N[0]}'; b=D[mem]+off; body=body.replace('@@',u)
    p=f'mov r7,sp; ldr.w r2,={b:#x}; mov sp,r2;' if sp else f'ldr.w r7,={b:#x};'
    r=f'mov sp,r7;' if sp else ''
    sz=size or 300+sum(2 if x.strip()=='nop' else 4 for x in (body+setup).split(';'))+2*lead
    return (key,f'''push {{r2-r7,r9-r12,lr}}; movs r6,#6; b.w .L{u}
.ltorg
.balign 32
.L{u}: {p} movs r1,#1; movs r2,#2; movs r3,#3; movs r5,#5; mov.w r9,#9; mov.w r10,#10; mov.w r11,#11; mov.w r12,#12; {setup} dsb; {"nop;"*24} isb; {"nop;"*lead} ldr.w r4,[r0]; {body} ldr.w lr,[r0]; {r} dsb; sub.w lr,lr,r4; str.w lr,[r8],#4; dsb; {"nop;"*8} subs r6,#1; bne.w .L{u}; pop {{r2-r7,r9-r12,lr}}; b.w .E{u}
.ltorg
.E{u}:''',sz)
def g(t): return Counter(t[2:]).most_common(1)[0][0]
def measure(C,name): return fastrun.measure(C,6,name)
def rows(a,f,rownames=None):
    # keys are (row, column)
    R={}
    for k in a: R.setdefault(k[0],[]).append(k)
    e=x=0
    for r,ks in R.items():
        A=[g(a[k]) for k in ks]; F=[g(f[k]) for k in ks]; un='~' if any(len(set(a[k][2:]))>1 for k in ks) else ''
        e+=sum(abs(p-q) for p,q in zip(A,F)); x+=sum(p==q for p,q in zip(A,F))
        if 'q' not in sys.argv: print(f'{r:28}',' '.join(f'{v:3}' for v in A),un,'' if A==F else '   | '+' '.join(f'{q-p:+3}' if p!=q else '  .' for p,q in zip(A,F)))
    print('unsteady',sum(len(set(v[2:]))>1 for v in a.values()),'error',e,'exact',x,'of',len(a))
