# SPDX-License-Identifier: Apache-2.0
from axd import *
D='adds r2,#1;'
def rows(T,R,pre=lambda n:D*n,post=''):
    X={f'{a}|{n}':pre(n)+b+post for a,b in T.items() for n in R}
    S=[(k,mk(i,0,b),720) for i,(k,b) in enumerate(X.items())]; c=mrun(S,5)
    for a in T: print(f'{a:10}',*(f'{m(c[f"{a}|{n}"])-n:3}' for n in R))
L='ldr.w r3,[r6]'
