# SPDX-License-Identifier: Apache-2.0
from multi import mrun
from ax3 import S1
from collections import Counter
m=lambda t:Counter(t[1:]).most_common(1)[0][0]
N=(8,12,13,14,15,16,17,18,20,24,28,31,32,33,34,40,48,50,56)
def v(i,n,narrow,flow,ins,k):
    s=S1(i,k,(ins+';')*n,'isb')
    if narrow: s=s.replace('mov r3,r6','mov r3,r9').replace('ldr r4,[r9]','ldr.n r4,[r3]')
    if flow: s=s.replace(' isb; ldr',' isb; '+flow+' ldr')
    return s
F={'isb':'','8w':'nop.w;'*8,'16w':'nop.w;'*16,'32n':'nop;'*32,'16n':'nop;'*16,'str+nw':'str.w r2,[sp,#-8];nop;nop;'+'nop.w;'*13}
X={(nw,f,ins,k):[v(0,n,nw,F[f],ins,k) for n in N] for ins in ('nop','nop.w','movs r2,#1;nop.w;nop') for nw in (0,1) for f in ('isb','16n','32n','str+nw') for k in (0,2)}
S=[];i=5000
for a,b in X.items():
    for n,s in zip(N,b): S.append(((a,n),s.replace('.Lq0',f'.Lq{i}').replace('q0s',f'q{i}s').replace('.q0o',f'.q{i}o'),900)); i+=1
import sys,pickle
if __name__!='__main__': raise ImportError
c=mrun(S,5); f=mrun(S,5,True); pickle.dump({f'nw{len(a[2])}:{a[0]}{a[1]}{a[3]}|{n}':m(c[(a,n)]) for a,n in c},open('nw.pkl','wb'))
print(' '*22,*(f'{n:3}' for n in N))
for a in X:
    x=[m(c[(a,n)]) for n in N]; y=[m(f[(a,n)]) for n in N]
    print(f'{"narrow" if a[0] else "wide":7}{a[1]:8}k{a[3]:<4}',*(f'{q:3}' for q in x),'' if x==y else '\n'+' '*12+'fluffy    '+' '.join(f'{q:3}' if p!=q else '  .' for p,q in zip(x,y)))
