# SPDX-License-Identifier: Apache-2.0
# a load from AXI SRAM at each place in lines of code there, and two: lead moves the start, a NOPs before, b after or between.
# Run with LABAXI=1, as c2.py and c3.py
from mt import *
import sys
C=[];no=lambda k:'nop;'*k
LD='ldr.w r3,[r7];'
for lead in range(4,20):
    for a in range(0,17): C.append(case(('1',lead,a,0),no(a)+LD,'axi',0,lead=lead))
    for a in (0,3,6,9): 
        for b in (1,2,4,6,8,12,16,24): C.append(case(('1',lead,a,b),no(a)+LD+no(b),'axi',0,lead=lead))
    for a in (0,1,2,4,6): 
        for h in (0,1,2,3,4,6,8): C.append(case(("2",lead,a,h),no(a)+LD+no(h)+'ldr.w r5,[r7,#64];','axi',0,lead=lead))
if __name__=='__main__':
    a,f=measure(C,'c1')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    d={k:g(f[k])-g(a[k]) for k in a}
    print('exact',sum(v==0 for v in d.values()),'of',len(d),'error',sum(map(abs,d.values())),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    def tab(t,cols,sel,name):
        print(name); 
        for lead in range(4,20): print(f'{lead:2} off {(84+2*lead+4)%32:2}',' '.join(f'{g(a[k]):3}' for k in sel(lead)),' | ',' '.join(f'{d[k]:+3}' if d[k] else '  .' for k in sel(lead)))
    tab('1',0,lambda l:[('1',l,x,0) for x in range(17)],'a NOPs, load')
    for x in (0,3,6,9): tab('1',0,lambda l:[('1',l,x,b) for b in (1,2,4,6,8,12,16,24)],f'{x} NOPs, load, b NOPs (1 2 4 6 8 12 16 24)')
    for x in (0,1,2,4,6): tab('2',0,lambda l:[('2',l,x,b) for b in (0,1,2,3,4,6,8)],f'{x} NOPs, load, g NOPs, load (0 1 2 3 4 6 8)')
