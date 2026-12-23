# SPDX-License-Identifier: Apache-2.0
from cmpk import *
F={}
Q='nop;'*8
P='movw r12,#0x9000; nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;'
P2='ldr r12,=0x20001000; nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;'
for nm,p in (('itcm',P),('dtcm',P2)):
  for o1,o2 in ((0,4),(4,0),(4,8),(0,8),(4,16),(8,0),(12,0x104),(0,12),(0,4),(0,20),(12,16)):
    F[f'{nm} ldr {o1},{o2}']=p+f'{{n}}ldr.w r2,[r12,#{o1}];ldr.w r3,[r12,#{o2}];'+Q
  F[f'{nm} 4 ldr']=p+f'{{n}}ldr.w r2,[r12];ldr.w r3,[r12,#4];ldr.w r2,[r12,#8];ldr.w r3,[r12,#12];'+Q
  F[f'{nm} ldrd']=p+f'{{n}}ldrd r2,r3,[r12];'+Q
  F[f'{nm} ldrd4']=p+f'{{n}}ldrd r2,r3,[r12,#4];'+Q
  F[f'{nm} str,str']=p+f'{{n}}str.w r2,[r12];str.w r3,[r12,#4];'+Q
  F[f'{nm} str,ldr']=p+f'{{n}}str.w r2,[r12];ldr.w r3,[r12,#4];'+Q
  F[f'{nm} str,ldr same']=p+f'{{n}}str.w r2,[r12];ldr.w r3,[r12];'+Q
  F[f'{nm} ldm4']=p+f'{{n}}ldm.w r12,{{{{r2,r3,r4,r5}}}};movs r5,#3;'+Q
F['mixed i,d']='ldr r4,=0x20001000;'+P+'{n}ldr.w r2,[r12];ldr.w r3,[r4,#4];'+Q
F['mixed d,i']='ldr r4,=0x20001000;'+P+'{n}ldr.w r2,[r4];ldr.w r3,[r12,#4];'+Q
F['mixed i,d same']='ldr r4,=0x20001000;'+P+'{n}ldr.w r2,[r12];ldr.w r3,[r4];'+Q
F['mixed str d,ldr i']='ldr r4,=0x20001000;'+P+'{n}str.w r2,[r4];ldr.w r3,[r12];'+Q
F['itcm 1 ldr']=P+'{n}ldr.w r2,[r12];'+Q
F['itcm pld']=P+'{n}pld [r12];'+Q
F['dtcm pld']=P2+'{n}pld [r12];'+Q
F['dtcm pld,pld']=P2+'{n}pld [r12];pld [r12,#4];'+Q
F['dtcm add,pld']=P2+'{n}add.w r2,r2,#1;pld [r12];'+Q
F['dtcm pld,add']=P2+'{n}pld [r12];add.w r2,r2,#1;'+Q
F['dtcm pld,ldr']=P2+'{n}pld [r12];ldr.w r2,[r12];'+Q
F['dtcm push,pld']=P2+'{n}push {{r2,r3}};pld [r12];pop {{r2,r3}};'+Q
F['dtcm mov r12,pld']=P2+'{n}add.w r12,r12,#4;pld [r12];'+Q
F['dtcm ldrd,pld']=P2+'{n}ldrd r2,r3,[r12];pld [r12];add.w r2,r2,#1;'+Q
F['dtcm ldrd,add,pld']=P2+'{n}ldrd r2,r3,[r12];pld [r12,#0x40];add.w r2,r2,#1;uadd8 r2,r2,r3;'+Q
table(F,(0,1,2,3),pre='',post=0)
