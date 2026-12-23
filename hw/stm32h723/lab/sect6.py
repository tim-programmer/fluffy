# SPDX-License-Identifier: Apache-2.0
from sect import *
A=sorted(a for a in D if 0x8100<=a<=0x81a4)
P='ldr r10,=0x20002008; movs r7,#0; movs r5,#1; movs r6,#0; mov r11,#0'
def cut(x,u):
    i=A.index(x); w=A[i+1]-x
    if w==4: return {x:f'b.w .LX{u}'}
    w2=A[i+2]-A[i+1]
    return {x:f'b.w .LX{u}',A[i+1]:'nop' if w2==4 else '.rept 0;nop;.endr'}
X=[0x8116,0x811a,0x811e,0x8122,0x8126,0x812c,0x8130,0x8132,0x8134,0x8138,0x813a,0x814a,0x814c,0x8150,0x8152,0x8154,0x8158,0x8160,0x8164,0x8168,0x816c,0x8170,0x8184,0x8188,0x8190,0x8194,0x8198,0x819c,0x81a0]
# r11 holds the start time in timed(): use r9 for fp in the section
def mk2(u,x):
    s={0x8160:'strd r7,r9,[sp,#8]',0x8176:'ldrsh.w r9,[r0],#2',0x817e:'smlabb r1,r9,r5,r1',0x819c:'ldrd r7,r9,[sp,#8]'}
    return mk(u,0x8114,0x81a4,P,{**s,**cut(x,u)})
S=[(f'8114..{x:x}',mk2(f'm{x:x}',x)) for x in X]
if __name__=='__main__': show(S)
