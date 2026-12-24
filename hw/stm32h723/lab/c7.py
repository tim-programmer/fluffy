# SPDX-License-Identifier: Apache-2.0
# what a line that is made to go costs the NOPs after it: each sequence with its stores in AXI SRAM, less the same in DTCM. lead: where it starts in a line of code
from mt import *
import sys
K={'str8':'str r1,[r7],#4;'*8,'strd4':''.join(f'strd r1,r2,[r7,#{8*i}];' for i in range(4)),'half5':''.join(f'str.w r1,[r7,#{o}];' for o in (0,8,16,24,0)),'gap':('str r1,[r7],#4;'+'nop;'*12)*8+'str r1,[r7],#4;'}
NN=tuple(range(0,60,3)); C=[]
for k,b in K.items():
    for l in range(0,16,2):
        for n in NN:
            for m in ('axi','dtcm'): C.append(case((k,l,n,m),b+'nop;'*n,m,0,lead=l))
if __name__=='__main__':
    a,f=measure(C,'c7')
    if 'dry' in sys.argv: a=f
    d={k:g(f[k])-g(a[k]) for k in a}; D=[d[k] for k in a if k[3]=='dtcm']; X=[d[k] for k in a if k[3]=='axi']
    E={k[:3]:d[k]-d[k[:3]+('dtcm',)] for k in a if k[3]=='axi'}; e=list(E.values())
    print('exact',X.count(0),'of',len(X),'error',sum(map(abs,X)),'dtcm',D.count(0),'cost',e.count(0),sum(map(abs,e)),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    if 'q' not in sys.argv:
        for k in K:
            for l in range(0,16,2):
                p=lambda t:' '.join(f'{g(t[k,l,n,"axi"])-g(t[k,l,n,"dtcm"]):2}' for n in NN)
                print(f'{k:5} {l:2} board {p(a)} | base error {sum(d[k,l,n,"dtcm"]!=0 for n in NN)}'); print(f'         model {p(f)}')
