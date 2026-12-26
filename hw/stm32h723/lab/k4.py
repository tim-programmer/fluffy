# SPDX-License-Identifier: Apache-2.0
"""Loads after stores that hit in the data cache, with code in ITCM. Used as k1.py. Everything is in the cache at first."""
from kc import *
D='adds r2,#1\n'
OPS={'w':('str.w','ldr.w'),'h':('strh.w','ldrh.w'),'b':('strb.w','ldrb.w')}
WARM=at(A)+''.join(f'ldr.w r3,[r6,#{32*i}]\n' for i in range(16))+SYNC
st=lambda n,s='w',r=3: f'{OPS[s][0]} r{r},[r6,#{n}]\n'
ld=lambda n,s='w',r=5: f'{OPS[s][1]} r{r},[r6,#{n}]\n'
T={}
def row(name,items): T[name]=([WARM]+[time(x) for x in items],len(items),1)
N=range(0,10)
for s in 'whb':
    for k in (0,4,8,12,32,36,256): row(f'store {s} 0, +n, load {s} {k}',[st(0,s)+D*n+ld(k,s) for n in N])
for k in (0,2,4): row(f'store h {k}, +n, load w 0',[st(k,'h')+D*n+ld(0) for n in N])
for k in (0,2,4,6): row(f'store w 0, +n, load h {k}',[st(0)+D*n+ld(k,'h') for n in N])
for a,b in ((0,4),(0,8),(0,32),(0,36)):
    for k in (0,4,8,64,68): row(f'store {a}, store {b}, +n, load {k}',[st(a)+st(b)+D*n+ld(k) for n in N])
for k in (0,4,64): row(f'store 0, +n, load {k}, then use',[st(0)+D*n+ld(k)+'adds r7,r5,#1\n' for n in N])
row('store 0, +n, load 64, load 68',[st(0)+D*n+ld(64)+ld(68,r=7) for n in N])
row('store 0, +n, load 64, load 64 again',[st(0)+D*n+ld(64)+ld(64,r=7) for n in N])
row('store 0, +n, load 64, load 72, load 80',[st(0)+D*n+ld(64)+ld(72,r=7)+ld(80,r=4) for n in N])
row('load 64, store 0, +n, load 72',[ld(64)+st(0)+D*n+ld(72,r=7) for n in N])
# Streams of a store and a load.
for ds in (0,4,8):
    for dl in (0,4,8): row(f'n times store {ds} on, load {dl} on',[''.join(st(ds*i)+ld(256+dl*i,r=(5,7)[i&1]) for i in range(n)) for n in (0,1,2,3,4,6,8,12,16)])
    row(f'n times store {ds} on, 2 loads',[''.join(st(ds*i)+ld(256+8*i)+ld(260+8*i,r=7) for i in range(n)) for n in (0,1,2,3,4,6,8,12,16)])
# How stores drain, by what goes on beside them.
M=tuple(range(0,19))
sd=lambda n: f'strd r3,r5,[r6,#{n}]\n'
row('n times store 8 on, load 8 on, finely',[''.join(st(8*i)+ld(256+8*i) for i in range(n)) for n in M])
row('n times store 4 on, load 8 on, finely',[''.join(st(4*i)+ld(256+8*i) for i in range(n)) for n in M])
row('n times store 0, load 8 on, finely',[''.join(st(0)+ld(256+8*i) for i in range(n)) for n in M])
row('n times store 32 on, load 8 on',[''.join(st(32*i)+ld(4+8*i) for i in range(n)) for n in M[:16]])
row('n times STRD 8 on, load 8 on',[''.join(sd(8*i)+ld(256+8*i) for i in range(n)) for n in M])
row('n times store 8 on, load 8 on, ADDS twice',[''.join(st(8*i)+ld(256+8*i)+D*2 for i in range(n)) for n in M])
row('n times store 8 on, load 8 on, ADDS 4 times',[''.join(st(8*i)+ld(256+8*i)+D*4 for i in range(n)) for n in M])
row('n times 2 stores 8 on, load 8 on',[''.join(st(16*i)+st(16*i+8)+ld(256+8*i) for i in range(n)) for n in M[:15]])
row('12 times store 8 on, load, then +n, twice more',[''.join(st(8*i)+ld(256+8*i) for i in range(5))+D*n+''.join(st(64+8*i)+ld(320+8*i) for i in range(4)) for n in M])
row('n stores 8 on, then 8 loads',[''.join(st(8*i) for i in range(n))+''.join(ld(256+8*i) for i in range(8)) for n in M])
C=[(k,case(p,on),9000) for k,(p,n,on) in T.items()]
if __name__=='__main__':
    fl,runs=go(C,'k4'); r=(runs or [fl])[0]; bad=0
    for k,(p,n,on) in T.items():
        d=[y-x for x,y in zip(r[k][:n],fl[k][:n])]; bad+=sum(x!=0 for x in d)
        print(f'{k:42}',*(f'{x:3}{f"({y:+})" if y else "":5}' for x,y in zip(r[k],d)))
    print(bad,'differ')
