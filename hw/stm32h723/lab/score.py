# SPDX-License-Identifier: Apache-2.0
# score.py board|fluffy [verbose]: the AXI data tables, with code where LABITCM says
import sys,os,pickle
from axlib import *
from axs import dw
import axd,axf
W='str.w r3,[r6]'; LD='ldr.w r5,[r6,#1024]'
T={}
def add(g,X):
    for k,b in X.items(): T[f'{g}:{k}']=b
R=(0,1,2,3,4,6,8,11,14,15,16,17,18,19,20,21,22,24,30)
add('ld',{f'{n}':D*n+L for n in R}); add('ldw',{f'{n}':'add.w r2,r2,#1;'*n+L for n in R})
add('pair',{f'{o}|{n}':D*n+L+f';ldr.w r5,[r6,#{o}]' for o in (4,8,12) for n in (0,1,2,5,9,13,14,15)})
add('gap',{f'{o}|{g}':L+';'+D*g+f'ldr.w r5,[r6,#{o}]' for g in range(0,14) for o in (4,8,12)})
add('multi',{f'{n}':dw(n,8,'ldr.w r5') for n in range(1,9)})
add('ldn',{f'{n}':L+';'+'nop;'*n for n in range(13)}); add('ldnw',{f'{n}':L+';'+'nop.w;'*n for n in range(0,25,2)})
add('st',{f'{st}|{n}':dw(n,st) for st in (0,4,8,32) for n in (1,2,3,4,5,6,7,8,9,10,12,14,16,20,24,32)})
add('stn',{f'{k}|{n}':dw(k,4)+'nop.w;'*n for k in (1,2,4) for n in range(0,25,2)})
add('stld',{f'{k}|{n}':dw(k)+D*n+LD for k in (1,2,3,4,5) for n in (0,1,2,4,8,12,16,20)})
add('fwd',{f'{k}|{n}':dw(k)+D*n+f'ldr.w r5,[r6,#{8*k-8}]' for k in (1,2,4) for n in (0,1,2,3,4,8,12,16)})
add('dsb',{f'{k}|{n}':dw(k)+D*n+'dsb' for k in (0,1,2,3,4) for n in (0,4,16)})
add('misc',{'ldrb+use':'ldrb.w r2,[r6];adds r2,#1','ld+use':L+';adds r3,#1','ldr.un':'ldr.w r2,[r6,#2]','ldrd':'ldrd r2,r3,[r6]','ldrd4':'ldrd r2,r3,[r6,#4]','ldm3':'ldm r6,{r2,r3,r5}','ldm4':'ldm.w r6,{r2,r3,r5,r12}','strd4':dw(4,8,'strd r2,r3'),'stm4':'stm.w r6,{r2,r3,r5,r12}','stm6':'stm.w r6,{r2,r3,r4,r5,r9,r12}','rmw':L+';adds r3,#1;'+W,'rmw4':(L+';adds r3,#1;'+W+';')*4,'copy4':''.join(f'ldr.w r3,[r6,#{4*i}];str.w r3,[r6,#{256+4*i}];' for i in range(4)),'copy8':''.join(f'ldr.w r3,[r6,#{4*i}];str.w r3,[r6,#{256+4*i}];' for i in range(8)),'isb':'isb','2isb':'isb;isb','dmb':'dmb'})
P='sc_itcm.pkl' if os.environ.get('LABITCM') else 'sc_axi.pkl'
S=[(k,mk(i,0,b),900) for i,(k,b) in enumerate(T.items())]
if sys.argv[1]=='board': pickle.dump({k:(m(v),len(set(v[1:]))) for k,v in mrun(S,5).items()},open(P,'wb')); print('saved',len(T))
else:
    c=pickle.load(open(P,'rb')); f=mrun(S,5,True); G={}
    for k in T: g,n=k.split(':'); G.setdefault(g,[]).append((n,c[k][0],m(f[k])))
    print(P,'exact',sum(a==b for v in G.values() for _,a,b in v),'/',len(T),'error',sum(abs(a-b) for v in G.values() for _,a,b in v),{g:sum(abs(a-b) for _,a,b in v) for g,v in G.items()})
    for g in sys.argv[2:]: print(g,' '.join(f'{n}:{a}/{b}' if a!=b else f'{n}:{a}' for n,a,b in G[g]))
