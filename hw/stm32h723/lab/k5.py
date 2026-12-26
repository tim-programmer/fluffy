# SPDX-License-Identifier: Apache-2.0
"""How fast stores that hit leave the store buffer for the data cache, with code in ITCM. Used as k1.py."""
from kc import *
from k4 import WARM,D,st,ld,sd
M=range(0,19)
T={}
def row(name,items): T[name]=([WARM]+[time(x) for x in items],len(items),1)
J=lambda f,n: ''.join(f(i) for i in range(n))
row('n stores 8 on',[J(lambda i:st(8*i),n) for n in M])
row('n stores 32 on',[J(lambda i:st(32*(i%16)),n) for n in M])
row('n stores 4 on',[J(lambda i:st(4*i),n) for n in M])
row('n STRD 8 on',[J(lambda i:sd(8*i),n) for n in M])
row('n byte stores 1 on',[J(lambda i:st(i,'b'),n) for n in M])
row('n stores, 2 doublewords by turns',[J(lambda i:st(32*(i%2)),n) for n in M])
row('n stores, 5 doublewords by turns',[J(lambda i:st(32*(i%5)),n) for n in M])
row('n times store 8 on, ADDS',[J(lambda i:st(8*i)+D,n) for n in M])
row('n times store 8 on, ADDS twice',[J(lambda i:st(8*i)+D*2,n) for n in M])
row('n times store 8 on, ADDS 3 times',[J(lambda i:st(8*i)+D*3,n) for n in M])
row('n times store 8 on, ADDS 4 times',[J(lambda i:st(8*i)+D*4,n) for n in M])
# As a swap in a sort does: loads of two words, and stores of both.
for g in (0,2,4,6,8): row(f'n swaps from both ends, {g} ADDS after each',[J(lambda i:ld(4*i)+ld(508-4*i,r=7)+st(4*i,r=7)+st(508-4*i,r=5)+D*g,n) for n in range(0,17)])
for g in (0,4,8): row(f'n swaps 8 on, {g} ADDS after each',[J(lambda i:ld(8*i)+ld(508-8*i,r=7)+st(8*i,r=7)+st(508-8*i,r=5)+D*g,n) for n in range(0,17)])
# After five stores, how long until there is room again.
row('4 stores 8 on, +n, 4 more',[J(lambda i:st(8*i),4)+D*n+J(lambda i:st(256+8*i),4) for n in M])
row('4 stores 8 on, +n, 1 more',[J(lambda i:st(8*i),4)+D*n+st(256) for n in M])
row('4 stores 8 on, +n, 2 more',[J(lambda i:st(8*i),4)+D*n+st(256)+st(264) for n in M])
row('4 stores 8 on, +n, DSB',[J(lambda i:st(8*i),4)+D*n+'dsb\n' for n in M])
row('store, +n, DSB',[st(0)+D*n+'dsb\n' for n in M])
row('STRD, +n, DSB',[sd(0)+D*n+'dsb\n' for n in M])
C=[(k,case(p,on),9000) for k,(p,n,on) in T.items()]
if __name__=='__main__':
    fl,runs=go(C,'k5'); r=(runs or [fl])[0]; bad=0
    for k,(p,n,on) in T.items():
        d=[y-x for x,y in zip(r[k][:n],fl[k][:n])]; bad+=sum(x!=0 for x in d)
        print(f'{k:42}',*(f'{x:3}{f"({y:+})" if y else "":5}' for x,y in zip(r[k],d)))
    print(bad,'differ')
