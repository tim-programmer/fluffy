# SPDX-License-Identifier: Apache-2.0
from axlib import *
W='str.w r3,[r6]'
def many(X,cols=8,k0=0):
    S=[(k,mk(i,k0,b),900) for i,(k,b) in enumerate(X.items())]; c=mrun(S,5); o=[]
    for k in X:
        t=c[k][1:]; o.append(f'{k:>13} {m(c[k]):3}{"~" if len(set(t))>1 else " "}')
    for i in range(0,len(o),cols): print('|'.join(o[i:i+cols]))
if __name__=='__main__':
    X={}
    for g in (0,1,2,3,4,5,6,8,10,12,16,24,40,80): X[f'st {g}n ld']=W+';'+D*g+'ldr.w r5,[r6]'
    for g in (0,2,4,8,16,40): X[f'st {g}n ld4']=W+';'+D*g+'ldr.w r5,[r6,#4]'
    for g in (0,2,4,8,16,40): X[f'st {g}n ld8']=W+';'+D*g+'ldr.w r5,[r6,#8]'
    for g in (0,4,16): X[f'st,st8 {g} ld']=W+';str.w r3,[r6,#8];'+D*g+'ldr.w r5,[r6]'
    for g in (0,4,16): X[f'stst8st16{g}ld']=W+';str.w r3,[r6,#8];str.w r3,[r6,#16];'+D*g+'ldr.w r5,[r6]'
    for g in (0,4,16): X[f'st5 {g} ld']=''.join(f'str.w r3,[r6,#{8*i}];' for i in range(5))+D*g+'ldr.w r5,[r6]'
    for g in (4,16): X[f'strb {g} ldr']='strb.w r3,[r6];'+D*g+'ldr.w r5,[r6]'; X[f'strb {g} ldrb']='strb.w r3,[r6];'+D*g+'ldrb.w r5,[r6]'; X[f'str {g} ldrb']=W+';'+D*g+'ldrb.w r5,[r6,#1]'; X[f'str {g} ldrh']=W+';'+D*g+'ldrh.w r5,[r6,#2]'; X[f'strd {g} ldrd']='strd r3,r5,[r6];'+D*g+'ldrd r3,r5,[r6]'; X[f'strd {g} ldr4']='strd r3,r5,[r6];'+D*g+'ldr.w r5,[r6,#4]'; X[f'st {g}ld,use']=W+';'+D*g+'ldr.w r5,[r6];adds r5,#1;adds r5,#1'; X[f'st {g}ld,n2']=W+';'+D*g+'ldr.w r5,[r6];nop;nop'
    X.update({'ld,ld again':L+';ldr.w r5,[r6]','st dsb ld':W+';dsb;'+L,'st,isb,ld':W+';isb;'+L,'dsb':'dsb','st 16 dsb':W+';'+D*16+'dsb','st 40 dsb':W+';'+D*40+'dsb','st ldsp ld':W+';'+D*8+'ldr.w r5,[sp];'+L,'st stsp ld':W+';'+D*4+'str.w r5,[sp,#-8];'+D*4+L,'st 2stsp ld':W+';'+D*4+'str.w r5,[sp,#-8];str.w r5,[sp,#-16];str.w r5,[sp,#-24];'+D*4+L,'ld add st':L+';adds r3,#1;'+W,'2x ldaddst':(L+';adds r3,#1;'+W+';')*2,'4x ldaddst':(L+';adds r3,#1;'+W+';')*4})
    many(X)
