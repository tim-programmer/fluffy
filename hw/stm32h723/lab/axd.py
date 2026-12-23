# SPDX-License-Identifier: Apache-2.0
# data in AXI SRAM (r6), code where LABAXI says; prints chip and Fluffy
import sys
from multi import mrun
from cont import mk
from collections import Counter
m=lambda t:Counter(t[1:]).most_common(1)[0][0]
def show(X,k0=0,cols=6):
    S=[(k,mk(i,k0,b),720) for i,(k,b) in enumerate(X.items())]
    c=mrun(S,5); f=mrun(S,5,True); o=[]
    for k in X: o.append(f'{k:>15} {m(c[k]):3}{m(f[k]):4}{"  " if m(c[k])==m(f[k]) else "<<"}{"~" if len(set(c[k][1:]))>1 else " "}')
    for i in range(0,len(o),cols): print(''.join(o[i:i+cols]))
if __name__=='__main__':
    X={}
    L='ldr.w r2,[r6]'
    for n in range(0,13): X[f'ld+n{n}']=L+';'+'nop;'*n
    for n in range(1,6): X[f'n{n}+ld']='nop;'*n+L
    X.update({'ld+use':L+';adds r2,#1','ld+use2':L+';adds r2,#1;adds r2,#1','ld+add':L+';adds r3,#1','ld+dep3':L+';adds r3,#1;adds r3,#1;adds r3,#1'})
    for o in (0,4,8,12,16,24,32,64,28): X[f'ld,ld{o}']=L+f';ldr.w r3,[r6,#{o}]'
    X['ld3']=L+';ldr.w r3,[r6,#4];ldr.w r2,[r6,#8]'; X['ld4']=L+';ldr.w r3,[r6,#4];ldr.w r2,[r6,#8];ldr.w r3,[r6,#12]'
    X['ld8']=''.join(f'ldr.w r2,[r6,#{4*i}];' for i in range(8)); X['ld4n']=(L+';nop;')*4; X['ld,2n,ld']=L+';nop;nop;ldr.w r3,[r6,#4]'; X['ld,use,ld']=L+';adds r2,#1;ldr.w r3,[r6,#4]'; X['ld,u,u,ld']=L+';adds r2,#1;adds r2,#1;ldr.w r3,[r6,#4]'
    X.update({'ldrb':'ldrb.w r2,[r6]','ldrh':'ldrh.w r2,[r6]','ldrb+use':'ldrb.w r2,[r6];adds r2,#1','ldrh.un':'ldrh.w r2,[r6,#3]','ldr.un':'ldr.w r2,[r6,#2]','ldr.un6':'ldr.w r2,[r6,#6]','ldrd':'ldrd r2,r3,[r6]','ldrd4':'ldrd r2,r3,[r6,#4]','ldm2':'ldm r6,{r2,r3}','ldm3':'ldm r6,{r2,r3,r5}','ldm4':'ldm.w r6,{r2,r3,r5,r7}'.replace('r5,r7','r5,r12'),'pld':'pld [r6]','ldrpost':'ldr.w r2,[r6],#4'})
    for n in range(1,9): X[f'st{n}']=''.join(f'str.w r2,[r6,#{4*i}];' for i in range(n)); X[f'st{n}s']='str.w r2,[r6];'*n; X[f'st{n}+8n']=X[f'st{n}']+'nop;'*8; X[f'st{n},ld']=X[f'st{n}']+'ldr.w r3,[r6,#64]'
    X.update({'st,dsb':'str.w r2,[r6];dsb','st2,dsb':X['st2']+'dsb','st4,dsb':X['st4']+'dsb','st,ld0':'str.w r2,[r6];ldr.w r3,[r6]','st,8n,ld':'str.w r2,[r6];'+'nop;'*8+'ldr.w r3,[r6,#64]','st,16n,ld':'str.w r2,[r6];'+'nop;'*16+'ldr.w r3,[r6,#64]','ld,st':L+';str.w r2,[r6]','ld,st3':L+';str.w r3,[r6,#4]','strb':'strb.w r2,[r6]','strb4':''.join(f'strb.w r2,[r6,#{i}];' for i in range(4)),'strd':'strd r2,r3,[r6]','strd2':'strd r2,r3,[r6];strd r2,r3,[r6,#8]','strd4':''.join(f'strd r2,r3,[r6,#{8*i}];' for i in range(4)),'stm4':'stm.w r6,{r2,r3,r5,r12}','stm6':'stm.w r6,{r2,r3,r4,r5,r9,r12}','ldst':(L+';str.w r2,[r6,#64];')*3})
    show(X)
