# SPDX-License-Identifier: Apache-2.0
# which of a load and the next line of code goes first, after streams that issue in other ways
from mt import *
import sys
C=[];LD='ldr.w r3,[r7];'
# start the timing at a chosen halfword: `pre` fills the lead
def add(name,lead,pre,a,ins,ln): 
    n=len([x for x in pre.split(';') if x.strip()])
    C.append(case((name,lead,a),ins*a+LD,'axi',0,lead=lead,setup='',size=420) if not pre else (lambda c:(c[0],c[1].replace(' isb; ',' isb; '+pre),c[2]))(case((name,lead,a),ins*a+LD,'axi',0,lead=lead,size=420)))
for lead in range(4,20):
    for a in range(0,14):
        add('shift',lead,'nop.w;',a,'nop;',2)       # pairs the other way round
        if a<10: add('wide',lead,'',a,'nop.w;',4)
        add('chain',lead,'',a,'adds r5,#1;',2)      # one a cycle
        if a<10: add('chainw',lead,'',a,'add.w r5,r5,#1;',4)
if __name__=='__main__':
    a,f=measure(C,'c2')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    d={k:g(f[k])-g(a[k]) for k in a}
    print('exact',sum(v==0 for v in d.values()),'of',len(d),'error',sum(map(abs,d.values())),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    for t,w,n,p in (('shift',2,14,4),('wide',4,10,0),('chain',2,14,0),('chainw',4,10,0)):
        print(t,'  value, then the offset of the load')
        for lead in range(4,20):
            o=88+2*lead+p
            print(f'{lead:2}',' '.join(f'{(o+w*x)%32:2}:{g(a[t,lead,x]):2}{d[t,lead,x] or ".":>3}' for x in range(n)))
