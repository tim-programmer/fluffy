# SPDX-License-Identifier: Apache-2.0
"""What starts and ends a handler with the caches on: MRS first, last or alone. Used as k8.py."""
from k8 import *
K={}
for n,(h,r) in {'bx':('','bx lr;'),'mrs ret':('','mrs r2,ipsr; bx lr;'),'mrs movs ret':('','mrs r2,ipsr; movs r2,#0; bx lr;'),'mrs body':('mrs r2,ipsr;','bx lr;'),'mrs 4nop ret':('','mrs r2,ipsr; nop; nop; nop; nop; bx lr;'),'8nop mrs ret':('nop;'*8,'mrs r2,ipsr; bx lr;'),'20nop mrs ret':('nop;'*20,'mrs r2,ipsr; bx lr;')}.items(): K[n]=dict(hb=h,ret=r)
def cases():
    return [case(f'{"".join(p)}|{i}{d}|{n} {b}',i,d,basic=b,**{**place(*p),**k}) for p in (('T','T','T'),('A','A','A'),('T','T','A')) for i,d in ((0,0),(1,1)) for n,k in K.items() for b in (0,1)]
if __name__=='__main__': main('k11',cases)
