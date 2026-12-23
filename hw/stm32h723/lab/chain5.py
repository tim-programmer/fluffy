# SPDX-License-Identifier: Apache-2.0
from multi import mrun
import port
no=lambda k:'nop;'*k
B={}
def f(n,body):
    for k in range(4): B[f'{n}|{k}']=no(k)+body
for w,g in (('b.w',6),('b.n',7)):
    for n in range(1,17): f(f'{w} x{n}',''.join(f'{w} @c{i};'+'nop;'*g+f'@c{i}: ' for i in range(n)))
    for n in range(1,9): f(f'{w} 2n x{n}',''.join(f'{w} @c{i};'+'nop;'*(g-2)+f'@c{i}: nop;nop;' for i in range(n)))
S=[(k,port.T(f'q{i}',0x20001000,b),560) for i,(k,b) in enumerate(B.items())]
if __name__=='__main__':
    import os
    c=mrun(S,5); g=mrun(S,5,True)
    for w in ('b.w','b.w 2n','b.n','b.n 2n'):
        for k in range(4):
            N=[n for n in range(1,17) if f'{w} x{n}|{k}' in c]
            a=[c[f'{w} x{n}|{k}'][4] for n in N]; b=[g[f'{w} x{n}|{k}'][4] for n in N]
            print(f'{w:8}|{k}',a,'\n     fluffy',b)
