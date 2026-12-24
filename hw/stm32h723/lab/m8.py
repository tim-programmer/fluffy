# SPDX-License-Identifier: Apache-2.0
from pat import *
C=[];K=(0,1,2,3,4,5,6,8,10,14)
def row(n,ps): C.extend(case((n,i),body(p),'axi',0) for i,p in enumerate(ps))
# the fourth place taken by a line that is older and still stored to
for P in ('A3B0A1A2','A3B0A1A0','A2B0A0A1','A1B0C0A0','A3B0B1A0','A0B0B1B2','B0A0B1A1','A3B0a2a4','A3B0a3A2','A3B0A2a2'):
    for t in toks(P)[::-1]:
        w=t[0].lower()+(str(2*int(t[1])+1) if t[0].isupper() else t[1])
        if ('k ?'+w) in [c[0][0].split(' ',1)[1] for c in C if c[0][0].startswith(P+' ')]: continue
        row(f'{P} k ?{w}',[P+'.'*k+f'?{w}' for k in K])
row('A3B0 stm A..',['A3B0&a32'[:4]+'.'*k+'&a24' for k in K])
def two(n1,n2,o,k,l): return f'push.w {regs(n1)}; push.w {regs(n2)}; {"nop;nop;"*k} {l}'
for n1,n2,o in ((3,3,4),(3,3,12),(2,4,8),(4,2,8),(2,3,0),(3,4,4),(1,4,4)):
    for l,x in (('pop.w {r1,r2};','pop2'),('ldr.w r1,[sp];','ldr0'),(f'ldr.w r1,[sp,#{4*(n1+n2)-4}];','ldrlast')):
        for k in K: C.append(case((f'push{n1} push{n2} @{o} k {x}',k),two(n1,n2,o,k,l) if n1>1 else f'str.w r1,[sp,#-4]!; push.w {regs(n2)}; {"nop;nop;"*k} {l}','axi',o,sp=True))
a,f=measure(C,'m8'); rows(a,f)
