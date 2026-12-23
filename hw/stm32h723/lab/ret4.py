# SPDX-License-Identifier: Apache-2.0
from multi import mrun
import port
no=lambda k:'nop;'*k
B={}
W='add.w r1,r1,#1;'
def f(n,after,sub='nop;'*6,ret='pop {r4,pc}',pre='push {r4,lr};',al=0):
    for k in range(4):
        B[f'{n}|{k}']=f'push {{r1,lr}};{no(k)}bl @f;{after};b.w @e;.balign 8;@l: .word 1,2,3,4,5,6;@f: {pre}{sub}{ret};@e: pop {{r1,lr}}'
f('ret',W); f('ret w w',W+W)
f('ret ldrlit 0','ldr.n r2,@l'); f('ret ldrlit 4','ldr.n r2,@l+4')
f('ret lit 0,4','ldr.n r2,@l;ldr.n r3,@l+4'); f('ret lit 4,8','ldr.n r2,@l+4;ldr.n r3,@l+8'); f('ret lit 4,8 add','ldr.n r2,@l+4;ldr.n r3,@l+8;add.w r1,r2,#1024')
f('ret lit 0,8','ldr.n r2,@l;ldr.n r3,@l+8'); f('ret lit 0,4 w','ldr.w r2,@l;ldr.w r3,@l+4')
f('ret nop lit 4,8','nop;ldr.n r2,@l+4;ldr.n r3,@l+8');f('ret nop3 lit 4,8','nop;nop;nop;ldr.n r2,@l+4;ldr.n r3,@l+8')
f('ret dtcm 4,8','ldr.w r2,[r6,#4];ldr.w r3,[r6,#8]')
f('bx lit 4,8','ldr.n r2,@l+4;ldr.n r3,@l+8',ret='bx lr',pre='')
f('bx lit 0,4','ldr.n r2,@l;ldr.n r3,@l+4',ret='bx lr',pre='')
f('bx dtcm 4,8','ldr.w r2,[r6,#4];ldr.w r3,[r6,#8]',ret='bx lr',pre='')
f('b lit 4,8','ldr.n r2,@l+4;ldr.n r3,@l+8',ret='b.w @r;@r2:',pre='')
B={k:v.replace('add.w r1,r1,#1;;','add.w r1,r1,#1;') for k,v in B.items() if not k.startswith('b lit')}
S=[(k,port.T(f'q{i}',0x20001000,b),250) for i,(k,b) in enumerate(B.items())]
if __name__=='__main__':
    c=mrun(S,5); f_=mrun(S,5,True)
    for n in dict.fromkeys(k.split('|')[0] for k in B):
        a=[c[f'{n}|{k}'][4] for k in range(4)]; g=[f_[f'{n}|{k}'][4] for k in range(4)]
        print(f'{n:20}',a,'' if a==g else f'fluffy {g}')
