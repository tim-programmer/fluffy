# SPDX-License-Identifier: Apache-2.0
# n loops that run twice, in one set of the branch target cache: tight ones (t) lie within a doubleword, others (w) across two. How many fit
# shows how many entries each takes
import b1,fastrun,sys
from b1 import P
T={'t':'movs r7,#2; 1: subs r7,#1; bne.n 1b; nop;','w':'nop; movs r7,#2; nop; 1: subs r7,#1; bne.n 1b; nop; nop; nop;'}
K=[(k,n) for k in 'tw' for n in range(3,19)]
C=[b1.wrap(q,'.balign 32;'+'nop;'*4+T[q[0]]*q[1],100+16*q[1]) for q in K]
if __name__=='__main__':
    a,f=fastrun.measure(C,P,'b3')
    for q in K: print(*q,*a[q],'|',*f[q],'' if a[q]==f[q] else '  *')
