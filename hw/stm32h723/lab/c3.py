# SPDX-License-Identifier: Apache-2.0
# the board's numbers for M7Cycles.AxiCodeAndLoads: the timer is read 20 bytes into a line, straight after the ISB
from mt import *
import sys
LD='ldr.w r3,[r7];'; I={'n':'nop;','w':'nop.w;','c':'add.w r2,r2,#1;'}; C=[]
for i,x in I.items():
    for a in range(0,24): C.append(case((i,a),x*a+LD,'axi',0,lead=0))
for h in range(0,12): C.append(case(('2',h),'nop;'*6+LD+'nop;'*h+'ldr.w r5,[r7,#1024];','axi',0,lead=0))
if __name__=='__main__':
    a,f=measure(C,'c3')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    for i in 'nwc2': print(i,' '.join(f'{g(a[k]):2}{g(f[k])-g(a[k]) or ".":>3}' for k in a if k[0]==i), 'unsteady',sum(len(set(a[k][2:]))>1 for k in a if k[0]==i))
