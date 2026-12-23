# SPDX-License-Identifier: Apache-2.0
from multi import mrun
import port
no=lambda k:'nop;'*k
B={}
def f(n,body):
    for k in range(4): B[f'{n}|{k}']=no(k)+body
for w,g in (('b.w',6),('b.n',7)):
    for n in (2,3,4,6):
        f(f'{w} x{n} same',''.join(f'{w} @c{i};'+'nop;'*g+f'@c{i}: ' for i in range(n))+'nop')
    for n in (2,3,4):
        f(f'{w} x{n} nop',''.join(f'{w} @c{i};'+'nop;'*(g-1)+f'@c{i}: nop;' for i in range(n))+'nop')
        f(f'{w} x{n} lit',''.join(f'{w} @c{i};'+'nop;'*(g-1)+f'@c{i}: ldr.n r2,[r6,#4];' for i in range(n))+'nop')
S=[(k,port.T(f'q{i}',0x20001000,b),250) for i,(k,b) in enumerate(B.items())]
if __name__=='__main__':
    c=mrun(S,5); g=mrun(S,5,True)
    for n in dict.fromkeys(k.split('|')[0] for k in B):
        a=[c[f'{n}|{k}'] for k in range(4)]; b=[g[f'{n}|{k}'] for k in range(4)]
        print(f'{n:22}','warm',[x[4] for x in a],'' if [x[4] for x in a]==[x[4] for x in b] else f'fluffy {[x[4] for x in b]}','| first',[x[0] for x in a],'' if [x[0] for x in a]==[x[0] for x in b] else f'fluffy {[x[0] for x in b]}')
