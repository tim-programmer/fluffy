# SPDX-License-Identifier: Apache-2.0
from cmpk import *
F={}
Q='nop;'*8
P='movw r12,#0x1000;movt r12,#0x2000;movw r4,#0x1000;movt r4,#0xe000;movw r5,#0;movt r5,#0x2401; nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;'
def f(n,b,x=1): F[f'{n} x{x}']=P+'{n}'+b*x+Q+'movs r4,#2;movs r5,#3;'
for x in (1,4):
  f('pld0,ldr0','pld [r12];ldr.w r2,[r12];',x)
  f('pld0,ldr4','pld [r12];ldr.w r2,[r12,#4];',x)
  f('ldr0,pld0','ldr.w r2,[r12];pld [r12];',x)
  f('ldr0,pld4','ldr.w r2,[r12];pld [r12,#4];',x)
  f('pld0,pld0','pld [r12];pld [r12];',x)
  f('pld0,pld4','pld [r12];pld [r12,#4];',x)
  f('str0,pld0','str.w r2,[r12];pld [r12];',x)
  f('str0,pld4','str.w r2,[r12];pld [r12,#4];',x)
  f('strb0,pld0','strb.w r2,[r12];pld [r12];',x)
  f('pld0,str0','pld [r12];str.w r2,[r12];',x)
  f('pld priv','pld [r4,#4];add.w r2,r2,#1;',x)
  f('pld axi','pld [r5];add.w r2,r2,#1;',x)
  f('pld0,mul','pld [r12];mul r2,r3,r3;',x)
  f('pld0,add','pld [r12];add.w r2,r2,#1;',x)
  f('pld0,add,add','pld [r12];add.w r2,r2,#1;add.w r3,r2,#1;',x)
  f('add r12,pld','add.w r12,r12,#4;pld [r12];',x)
  f('ldr r3,pld r3','ldr.w r3,[r12];pld [r3];',x)
  f('pld reg','pld [r12,r3,lsl #2];add.w r2,r2,#1;',x)
  f('add r3,pld reg','and.w r3,r3,#4;pld [r12,r3,lsl #2];',x)
  f('pli','pli [r12];add.w r2,r2,#1;',x)
  f('add r12,pli','add.w r12,r12,#4;pli [r12];',x)
  f('ldrd,pld','ldrd r2,r3,[r12];pld [r12];',x)
table(F,(0,1,2),pre='',post=0)
