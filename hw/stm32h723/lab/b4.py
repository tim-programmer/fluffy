# SPDX-License-Identifier: Apache-2.0
# As b1.py with 6 to 24 passes
import b1,fastrun
from b1 import P
C=[b1.wrap(q,b1.loop(*q),120,'dsb; isb;') for q in [(N,p,k,o) for N in (6,7,8,9,10,12,16,24) for p in (0,1,2,3,4,6) for k in (0,1) for o in (0,1,2,3)]]
if __name__=='__main__':
    a,f=fastrun.measure(C,P,'b4')
    for r in range(P): print('run',r+1,'exact',sum(a[c][r]==f[c][r] for c in a),'of',len(a),'error',sum(abs(a[c][r]-f[c][r]) for c in a))
