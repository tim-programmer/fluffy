# SPDX-License-Identifier: Apache-2.0
from cmpk import *
F={}
Q='nop;'*8
P='movw r12,#0x9000; movw r4,#0x1000;movt r4,#0x2000;nop;nop;nop;nop;nop;nop;nop;nop;ldrd r2,r3,[r4];nop;nop;nop;nop;nop;nop;'
def f(n,b): F[n]=P+'{n}'+b+Q
f('4,8','ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];')
for u in ('r2','r3'):
  f('4,8 use '+u,f'ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];add.w {u},{u},#1;')
  f('4,8 use2 '+u,f'ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];add.w {u},{u},#1;add.w {u},{u},#1;add.w {u},{u},#1;')
  f('4,8 use2w '+u,f'ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];nop;add.w {u},{u},#1;add.w {u},{u},#1;add.w {u},{u},#1;')
  f('0,4 use2 '+u,f'ldr.w r2,[r12];ldr.w r3,[r12,#4];add.w {u},{u},#1;add.w {u},{u},#1;add.w {u},{u},#1;')
  f('0,8 use2 '+u,f'ldr.w r2,[r12];ldr.w r3,[r12,#8];add.w {u},{u},#1;add.w {u},{u},#1;add.w {u},{u},#1;')
f('4,8 ldrd','ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];ldrb.w r2,[r4];')
f('4,8,ldr','ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];ldr.w r2,[r4,#4];')
f('4,8,nop.w','ldr.w r2,[r12,#4];ldr.w r3,[r12,#8];nop.w;nop.w;nop.w;')
f('lit4,8','ldr.n r2,.L1@+4;ldr.n r3,.L1@+8;b.n .L2@;.balign 8;.L1@: .word 1,2,3,4;.L2@:')
f('lit4,8 use r2','ldr.n r2,.L1@+4;ldr.n r3,.L1@+8;add.w r5,r2,#1024;b.n .L2@;.balign 8;.L1@: .word 1,2,3,4;.L2@: movs r5,#3;')
f('lit4,8 use r2 w','ldr.w r2,.L1@+4;ldr.w r3,.L1@+8;add.w r5,r2,#1024;b.n .L2@;.balign 8;.L1@: .word 1,2,3,4;.L2@: movs r5,#3;')
for j in ('bl .L3@; b.n .L2@;.L3@: bx lr;.L2@:',):
  f('ret then 4,8 use','push {{r4,lr}};nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;bl .L3@;ldr.n r2,.L1@+4;ldr.n r3,.L1@+8;add.w r5,r2,#1024;b.n .L2@;.L3@: push {{r4,r5,lr}};nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;pop {{r4,r5,pc}};.balign 8;.L1@: .word 1,2,3,4;.L2@: movs r5,#3;pop {{r4,lr}};')
  f('ret then 4,8','push {{r4,lr}};nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;bl .L3@;ldr.n r2,.L1@+4;ldr.n r3,.L1@+8;b.n .L2@;.L3@: push {{r4,r5,lr}};nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;pop {{r4,r5,pc}};.balign 8;.L1@: .word 1,2,3,4;.L2@: movs r5,#3;pop {{r4,lr}};')
import cmpk
K=range(0,4)
S=[]
for i,(n,b) in enumerate(F.items()):
  for k in K: S.append((f'{n}|{k}',b.replace('@',f'{i}_{k}').format(n=no(k))))
r=run(S,3);f_=frun(S,3)
for n in F:
  a=[r[f'{n}|{k}'][2] for k in K];g=[f_[f'{n}|{k}'][2] for k in K]
  print(f'{n:20}',a,'' if a==g else f'fluffy {g}')
