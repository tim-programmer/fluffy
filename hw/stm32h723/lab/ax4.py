# SPDX-License-Identifier: Apache-2.0
import ax3,pickle
from ax3 import S1
from multi import mrun
from collections import Counter
# isb at k-2; ldr timer at k; p nops.w; b.w to offset t of another line; n wides
B={}
for k in (0,8):
    for p in (0,1,2,3,4,6,8,10):
        for t in (0,4,8,12):
            for n in (0,1,4): B[f'{k}|{p}|{t}|{n}']=(k,'nop.w;'*p+'b.w @a;.balign 32;nop.w;nop.w;.balign 32;'+'nop;'*t+'@a: '+'nop.w;'*n)
C={}
for p in (0,2,4,8):  # chains, and loops
    for c in (1,2,3,4): C[f'chain|{p}|{c}']=(0,'nop.w;'*p+''.join(f'b.w @x{i}a;.balign 32;nop.w;.balign 32;@x{i}a: ' for i in range(c)))
    for c in (2,4,8): C[f'loop|{p}|{c}']=(0,f'movs r2,#{c};b.w @a;.balign 32;@a: '+'nop.w;'*p+'subs r2,#1;bne.w @a')
if __name__=='__main__':
    res={}
    for D in (B,C):
        S=[(k,S1(i,o,b,'isb'),760) for i,(k,(o,b)) in enumerate(D.items())]; res.update(mrun(S,5))
    pickle.dump(res,open('ax4.pkl','wb'))
    w=lambda k:Counter(res[k][2:]).most_common(1)[0][0]
    for k in (0,8):
        for p in (0,1,2,3,4,6,8,10):
            print(f'k{k:2} p{p:2}  warm',*(f'{[w(f"{k}|{p}|{t}|{n}") for n in (0,1,4)]}' for t in (0,4,8,12)),'  cold',*(f'{[res[f"{k}|{p}|{t}|{n}"][0] for n in (0,1,4)]}' for t in (0,4,8,12)))
    for k in C: print(k,res[k],end='; ')
