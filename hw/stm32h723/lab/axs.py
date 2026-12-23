# SPDX-License-Identifier: Apache-2.0
from axf import *
import axf
dw=lambda n,step=8,op='str.w r3':''.join(f'{op},[r6,#{step*i}];' for i in range(n))
def tab(T,R,size=900):
    X={(a,n):f(n) for a,f in T.items() for n in R}
    S=[(f'{a}|{n}',mk(i,0,b),size) for i,((a,n),b) in enumerate(X.items())]; c=mrun(S,5)
    print(' '*13,*(f'{n:4}' for n in R))
    for a in T: print(f'{a:13}',*(f'{m(c[f"{a}|{n}"]):4}' for n in R))
if __name__=='__main__':
    LD='ldr.w r5,[r6,#1024]'
    tab({'st dw':lambda n:dw(n),'st w':lambda n:dw(n,4),'st same':lambda n:dw(n,0),'strb':lambda n:dw(n,1,'strb.w r3'),'strh8':lambda n:dw(n,8,'strh.w r3'),'strd':lambda n:dw(n,8,'strd r3,r5'),'st dw 32':lambda n:dw(n,32),'dw+add':lambda n:''.join(f'str.w r3,[r6,#{8*i}];adds r2,#1;adds r2,#1;' for i in range(n)),
     'dw,30,ld':lambda n:dw(n)+D*30+LD,'w,30,ld':lambda n:dw(n,4)+D*30+LD,'dw,ld':lambda n:dw(n)+LD,'dw,30,dsb':lambda n:dw(n)+D*30+'dsb','w,30,dsb':lambda n:dw(n,4)+D*30+'dsb','dw,dsb':lambda n:dw(n)+'dsb'},(0,1,2,3,4,5,6,7,8,9,10,12,14,16,20,24,32))
    tab({f'dw{k},n,ld':(lambda n,k=k:dw(k)+D*n+LD) for k in (1,2,3,4,5,6,8)},range(0,30,1))
    tab({f'dw{k},n,ld0':(lambda n,k=k:dw(k)+D*n+'ldr.w r5,[r6]') for k in (2,3,4)},range(0,30,2))
    tab({f'dw{k},ld last':(lambda n,k=k:dw(k)+D*n+f'ldr.w r5,[r6,#{8*k-8}]') for k in (2,3,4)},range(0,30,2))
    tab({f'dw{k},ld prev':(lambda n,k=k:dw(k)+D*n+f'ldr.w r5,[r6,#{8*k-16}]') for k in (2,3,4)},range(0,30,2))
