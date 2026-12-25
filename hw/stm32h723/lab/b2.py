# SPDX-License-Identifier: Apache-2.0
# The loops of b1.py, each 16 times at the same place in a line, so that their entries in the branch target cache come at every position of a set
import b1,fastrun,sys
from b1 import P
def loop(N,p,k,o,c): return '.balign 32;'+'nop;'*2+b1.loop(N,p,k,o)
# one more branch in the loop's set before each copy makes the position move by an odd number
def case(q):
    N,p,k,o,c=q; at=(2+1+o+p+1+k)%4
    n,body,z=b1.wrap(q,loop(*q),140+2*(p+k+o),'dsb; isb;'); x='.balign 32;'+'nop;'*(at+4)+f'b.n .X{b1.wrap.n};'+'.balign 32;.X%d:'%b1.wrap.n
    return (n,body.replace('mov.w r12',x+'mov.w r12',1),z+140)
K=[(N,p,0,0,c) for N in (2,3,4,5) for p in (0,1,2,3,4,6) for c in range(16)]
C=[case(q) for q in K]
if __name__=='__main__':
    a,f=fastrun.measure(C,P,'b2')
    for q in K:
        if q[4]==0:
            for r in (0,1,2): print(q[:2],'run',r+1,'board',*[f'{a[q[:4]+(c,)][r]:2}' for c in range(16)],'| model',*sorted({f[q[:4]+(c,)][r] for c in range(16)}))
