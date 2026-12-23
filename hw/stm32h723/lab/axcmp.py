# SPDX-License-Identifier: Apache-2.0
import ax3,ax4,pickle,sys
from ax3 import S1
from multi import mrun
from collections import Counter
m=lambda t:Counter(t[2:]).most_common(1)[0][0]
bad={}
for st in ('isb','div'):
    R=pickle.load(open(f'ax3{st}.pkl','rb'))
    B={k:(int(k.split('|')[1]),(k.split('|')[0]+';')*int(k.split('|')[2])) for k in R}
    F=mrun([(k,S1(i,o,b,st),640) for i,(k,(o,b)) in enumerate(B.items())],5,True)
    for w in ('nop','nop.w'):
        for k in (0,2,4,6,8,10,12,14):
            a=[R[f'{w}|{k}|{n}'] for n in range(25)]; b=[m(F[f'{w}|{k}|{n}']) for n in range(25)]
            if a!=b: print(st,w,k,'\n  ',a,'\n  ',b)
R=pickle.load(open('ax4.pkl','rb')); n=0
for D in (ax4.B,ax4.C):
    F=mrun([(k,S1(i,o,b,'isb'),760) for i,(k,(o,b)) in enumerate(D.items())],5,True)
    w=sum(m(R[k])!=m(F[k]) for k in D); c=sum(R[k][0]!=F[k][0] for k in D)
    print(len(D),'warm wrong',w,'cold wrong',c)
    for k in D:
        if (R[k][0],m(R[k]))!=(F[k][0],m(F[k])) and n<30: n+=1; print('  ',k,R[k],F[k])
