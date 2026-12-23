# SPDX-License-Identifier: Apache-2.0
from multi import mrun
from ax3 import S1
from collections import Counter
X={}
for r in ('ipsr','primask','control','basepri','apsr'):
    X[r]=f'mrs r2,{r}'; X[r+'+use']=f'mrs r2,{r};adds r2,#1'
    X['a+'+r]=f'nop;mrs r2,{r}'
X.update({'mrs2':'mrs r2,ipsr;mrs r3,ipsr','mrs3':'mrs r2,ipsr;mrs r3,ipsr;mrs r2,ipsr','mrs+mul':'mrs r2,ipsr;muls r3,r3','mrs+6nop':'mrs r2,ipsr;nop;nop;nop;nop;nop;nop','ld+mrs':'ldr r2,[r6];mrs r3,ipsr','mul+mrs':'muls r2,r2;mrs r3,ipsr','mrs+b':'mrs r2,ipsr;b.w @t;nop.w;@t:','mrs+movs+b':'mrs r2,ipsr;movs r3,#0;b.w @t;nop.w;@t:','movs+b':'movs r3,#0;b.w @t;nop.w;@t:',
 'mrs+movs+bx':'adr r12,@t;adds r12,#1;nop;nop;nop;nop;nop;nop;mrs r2,ipsr;movs r3,#0;bx r12;.balign 4;@t:'.replace('adds','add'),'movs+bx':'adr r12,@t;add r12,#1;nop;nop;nop;nop;nop;nop;movs r3,#0;bx r12;.balign 4;@t:',
 'msrp':'mrs r2,primask;msr primask,r2','cps':'cpsid i;cpsie i','cpsid':'cpsid i','msrb':'movs r2,#0;msr basepri,r2','msrc':'mrs r2,control;msr control,r2','empty':'','nop6':'nop;nop;nop;nop;nop;nop'})
S=[(k,S1(i,0,b,'isb'),640) for i,(k,b) in enumerate(X.items())]
m=lambda t:Counter(t[1:]).most_common(1)[0][0]
c=mrun(S,5); f=mrun(S,5,True)
for k in X: print(f'{k:14}{m(c[k]):3}{m(f[k]):4}', '' if m(c[k])==m(f[k]) else '<<',c[k] if len(set(c[k][1:]))>1 else '')
