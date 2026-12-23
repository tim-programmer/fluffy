# SPDX-License-Identifier: Apache-2.0
from multi import mrun
import port
no=lambda k:'nop;'*k
B={}
def f(n,body):
    for k in range(4): B[f'{n}|{k}']=no(k)+body
ST={'dsb':'dsb;','div':'movs r2,#3;ldr r4,=0x7fffffff;udiv r2,r4,r2;add r2,r2,#1;'}
ST={'dsb':'dsb;','pvt':'ldr.w r2,[r9];add.w r2,r2,#1;'}
for st,c in ST.items():
    for k0 in (0,4,8):
        for n in (0,1,2,3,4):
            f(f'{st} {k0}n b.w x{n}',c+'nop;'*k0+''.join(f'b.w @c{i};nop;nop;nop;nop;nop;nop;@c{i}: ' for i in range(n)))
    f(f'{st} 24w',c+'nop.w;'*24)
    f(f'{st} 12w',c+'nop.w;'*12)
S=[(k,port.T(f'q{i}',0x20001000,b),250) for i,(k,b) in enumerate(B.items())]
if __name__=='__main__':
    c=mrun(S,5); g=mrun(S,5,True)
    for n in dict.fromkeys(k.split('|')[0] for k in B):
        a=[c[f'{n}|{k}'] for k in range(4)]; b=[g[f'{n}|{k}'] for k in range(4)]
        print(f'{n:22}','warm',[x[4] for x in a],'' if [x[4] for x in a]==[x[4] for x in b] else f'fluffy {[x[4] for x in b]}','| first',[x[0] for x in a],'' if [x[0] for x in a]==[x[0] for x in b] else f'fluffy {[x[0] for x in b]}')
