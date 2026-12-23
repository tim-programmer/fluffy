# SPDX-License-Identifier: Apache-2.0
from multi import mrun
from ax3 import S1
from collections import Counter
M='mrs r2,ipsr'
X={'n1':'nop;'+M,'n2':'nop;nop;'+M,'n3':'nop;nop;nop;'+M,'n4':'nop;nop;nop;nop;'+M,'n5':'nop;nop;nop;nop;nop;'+M,
'add1':'add.w r3,r3,#1;'+M,'addd':'add.w r3,r3,#1;add.w r3,r3,#1;'+M,'mul2':'nop;mul r3,r3,r3;'+M,'mul3':'nop;nop;mul r3,r3,r3;'+M,'sh':'nop;add.w r3,r3,r3,lsl #3;'+M,
'ld':'nop;ldr r2,[r6];'+M.replace('r2','r3'),'ld1':'nop;nop;ldr r2,[r6];'+M,'st':'nop;str r2,[r6];'+M.replace('r2','r3'),'st1':'nop;nop;str r2,[r6];'+M,'div':'nop;movs r3,#9;udiv r3,r3,r3;'+M,
'fl':'vldr s1,[r6];'+M if 0 else 'nop','cmp':'cmp r3,r3;'+M,
'M':M,'M+b':M+';b.w @t;nop.w;@t:','M+b+n2':M+';b.w @t;nop.w;@t: nop;nop','M+b+n1':M+';b.w @t;nop.w;@t: nop','M+n+b+n2':M+';nop;b.w @t;nop.w;@t: nop;nop','M+n2+b':M+';nop;nop;b.w @t;nop.w;@t:','M+bne':'movs r3,#0;'+M+';bne.w @t;nop;@t:','M+cbz':'movs r3,#0;nop;'+M+';cbz r3,@t;nop;@t:','M+b+b':M+';b.w @t;nop.w;@t:b.w @v;nop.w;@v:',
'M+ld':M+';ldr r3,[r6]','M+st':M+';str r3,[r6]','M+mul+use':M+';muls r3,r3;adds r3,#1','M+use+n':M+';adds r2,#1;adds r2,#1','M+n1':M+';nop','M+n2':M+';nop;nop','M+n3':M+';nop;nop;nop','M+dsb':M+';dsb','M+isb':M+';isb','isb':'isb','dsb':'dsb','isb+M':'isb;'+M,'dsb+M':'dsb;'+M,'M+n+M':M+';nop;'+M,'M+n2+M':M+';nop;nop;'+M,'M+n3+M':M+';nop;nop;nop;'+M,
'b+M':'nop;b.w @t;nop.w;@t:'+M,'msr+b':'movs r2,#0;msr basepri,r2;b.w @t;nop.w;@t:','n+dsb':'nop;nop;dsb','dmb':'dmb','it':'cmp r3,r3;it eq;mrseq r2,ipsr','nop.b':'nop;b.w @t;nop.w;@t:','vmrs':'nop','push':'push {r2,r3};pop {r2,r3};'+M,'pushM':'push {r2,r3};'+M+';pop {r2,r3}'}
S=[(k,S1(i,0,b,'isb'),640) for i,(k,b) in enumerate(X.items())]
m=lambda t:Counter(t[1:]).most_common(1)[0][0]
c=mrun(S,5); f=mrun(S,5,True)
for k in X: print(f'{k:14}{m(c[k]):3}{m(f[k]):4}', '' if m(c[k])==m(f[k]) else '<<',c[k] if len(set(c[k][1:]))>1 else '')
