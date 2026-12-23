# SPDX-License-Identifier: Apache-2.0
"""Random straight-line programs: chip vs Fluffy, failures reduced to minimal sequences. mini.py seed count"""
import random,sys,collections,time
from lab import run
from flf import frun
import lab
R=['r2','r4','r5','r7']
def ins(g):
    d,a,b,c=[g.choice(R) for _ in range(4)]; o=g.choice([0,4,8,12]); 
    return g.choice([
     f'adds.n {d},{a},#1',f'adds.n {d},{a},{b}',f'subs.n {d},#3',f'movs.n {d},#3',f'mov.n {d},{a}',f'cmp.n {a},{b}',f'cmp.n {a},#5',f'ands.n {d},{b}',f'orrs.n {d},{b}',f'lsls.n {d},{a},#1',f'asrs.n {d},{a},#1',f'lsrs.n {d},{b}',f'negs.n {d},{b}',f'adds.n {d},#1',
     f'add.w {d},{a},#1',f'add.w {d},{a},{b}',f'add.w {d},{a},{b},lsl #2',f'eor.w {d},{a},{b},lsr #1',f'and.w {d},{a},{b}',f'sub.w {d},{a},{b}',f'orr.w {d},{a},#1',f'mov.w {d},{a},lsl #2',f'cmp.w {a},{b},lsl #1',f'tst.w {a},#4',f'sbfx {d},{a},#0,#1',f'ubfx {d},{a},#3,#5',f'uxtb.w {d},{a}',f'clz {d},{a}',f'rev.w {d},{a}',f'lsl.w {d},{a},{b}',f'movw {d},#511',f'bfi {d},{a},#3,#4',
     f'mul {d},{a},{b}',f'mla {d},{a},{b},{c}',f'mls {d},{a},{b},{c}',f'smlabb {d},{a},{b},{c}',f'muls.n {d},{b},{d}',
     f'ldr.w {d},[r6,#{o}]',f'ldr.n {d},[r6,#{o}]',f'ldrh.w {d},[r6,#{o}]',f'ldrsh.w {d},[r6,#{o}]',f'ldrb.w {d},[r6,#{o}]',f'ldr.w {d},[r12],#4',f'ldrh.w {d},[r12],#2',f'str.w {d},[r12],#4',f'str.w {d},[r6,#{o+32}]',f'strh.w {d},[r6,#{o+32}]',f'str.n {d},[r6,#{o+32}]',
     f'ldr.w r12,[r6,#96]',f'ldr.w {d},[r12,#{o}]',f'add.w r12,r12,#0','nop','nop','nop.w',
     'movs.n r3,#4','add.w r3,r3,#0','asrs.n r3,r3,#1','adds.n r3,#1','lsls.n r3,r3,#1',f'ldr.w {d},[r6,r3,lsl #2]',f'ldr.w {d},[r12,r3,lsl #2]',f'ldr.w {d},[r6,r3,lsl #2]',f'ldrh.w {d},[r6,r3,lsl #1]',f'ldrsh.n {d},[r6,r3]',f'cmp.n {a},{b};it mi;addmi {d},#1',f'it ne;movne {d},{a}',f'itt eq;addeq {d},#4;moveq {a},{b}',f'add.w r3,r6,r3,lsl #2;sub.w r3,r3,r6',f'ldrd {d},r3,[r6,#{o}];movs r3,#2',f'strd {d},{a},[r6,#{o+32}]',f'cmp.w {a},#256'])
def cmpb(progs):
    S=[(str(i),'movs.n r3,#2; '+('; '.join(p) if p else 'nop')) for i,p in enumerate(progs)]
    r=run(S,1); f=frun(S,1); return [(r[str(i)][0],f[str(i)][0]) for i in range(len(progs))]
if __name__=='__main__':
    g=random.Random(int(sys.argv[1])); n=int(sys.argv[2]); L=int(sys.argv[3]) if len(sys.argv)>3 else 10
    P=[[ins(g) for _ in range(L)] for _ in range(n)]
    res=cmpb(P); bad=[p for p,(a,b) in zip(P,res) if a!=b]
    print(f'{n-len(bad)}/{n} match',sorted(collections.Counter(a-b for a,b in res).items()),flush=True)
    t0=time.time(); cur=bad[:60]; done=[]
    while cur and time.time()-t0<70:
        C=[(i,j) for i,p in enumerate(cur) for j in range(len(p))]
        r=cmpb([cur[i][:j]+cur[i][j+1:] for i,j in C]); nxt={}
        for (i,j),(a,b) in zip(C,r):
            if a!=b and i not in nxt: nxt[i]=cur[i][:j]+cur[i][j+1:]
        done+=[p for i,p in enumerate(cur) if i not in nxt]; cur=list(nxt.values())
    done+=cur; r=cmpb(done)
    u=collections.Counter(('; '.join(p),a,b) for p,(a,b) in zip(done,r))
    for (p,a,b),c in sorted(u.items(),key=lambda x:len(x[0][0])): print(f'chip {a} fluffy {b}  {p}')
