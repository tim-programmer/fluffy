# SPDX-License-Identifier: Apache-2.0
# n doublewords wait for AXI SRAM, then a store to DTCM whose base register is in it (L), at its end (H) or just below it (B), after
# different instructions. A load of what waited, g NOPs later, shows whether that was made to go, and when
from mt import *
import sys
OPS={'str':'str.w r3,[r9,#-8];','str!':'str.w r3,[r9,#-4]!;','strd':'strd r3,r2,[r9,#-8];','stmdb2':'stmdb r9!,{r2,r3};','stmdb8':'stmdb r9!,{r1,r2,r3,r4,r5,r10,r11,r12};','2str':'str.w r3,[r9,#-8]; str.w r2,[r9,#-16];'}
P={'8':'nop;'*8,'9':'nop;'*9,'a8':'adds r3,#1;'*8,'a7n':'adds r3,#1;'*7+'nop;','8a':'nop;'*8+'adds r3,#1;','m':'nop;'*8+'mul r3,r3,r5;','l':'nop;'*8+'ldr r3,[r7,#64];'}
B={'L':0x2001ffc0,'H':0x20020000,'B':0x1ffffffc}
def body(n,o,h,p,q): return 'nop;'*20+''.join(f'str.w r3,[r7,#{8*i}];' for i in range(n))+P[p]+(OPS[o].replace('#-','#') if h=='B' else OPS[o])+'nop;'*q+'ldr.w r2,[r7];'
# The lab's own stack is at the end of DTCM too: keep what is there meanwhile.
def keep(c,u):
    k,t,n=c; cp=lambda a,b,l: f'ldr r3,={a:#x}; ldr r5,={b:#x}; mov.w r2,#128; {l}{u}: ldr r1,[r3],#4; str r1,[r5],#4; subs r2,#4; bne {l}{u};'
    for a,x in (('movs r6,#6;',cp(0x2001ff80,0x20006000,'.Lsa')),('pop {r2-r7,r9-r12,lr};',cp(0x20006000,0x2001ff80,'.Lsb'))): assert t.count(a)==1; t=t.replace(a,x+a)
    return k,t,n+150
K=[(o,h,n,p,q) for o in OPS for h in 'LHB' for n in (3,4) for p in P for q in (0,1) if not (h=='B' and '!' in OPS[o])]
C=[keep(case((o,h,n,p,q),body(n,o,h,p,q),'axi',setup=f'ldr.w r9,={B[h]:#x}; '),i) for i,(o,h,n,p,q) in enumerate(K)]
if __name__=='__main__':
    a,f=measure(C,'e2'); A={k:g(a[k]) for k in a}; F={k:g(f[k]) for k in a}
    print('exact',sum(A[k]==F[k] for k in a),'of',len(a),'error',sum(abs(A[k]-F[k]) for k in a))
    if 'q' not in sys.argv:
        for r in dict.fromkeys(k[:3] for k in a): print(f'{r[0]:7}',*r[1:],'|',' | '.join(p+''.join(f'{A[*r,p,q]:4}{F[*r,p,q]-A[*r,p,q] or ".":>3}' for q in (0,1)) for p in P))
