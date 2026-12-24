# SPDX-License-Identifier: Apache-2.0
# held out: random loads, stores and transfers of several registers, all to AXI SRAM, measured after the rules were chosen
import random,sys,os
from mt import *
R=random.Random(777003); C=[]
def mk(i):
    o=[]
    for _ in range(R.randint(3,9)):
        k=R.random(); off=4*R.randint(0,31); n=R.choice((2,2,3,4,4,5,6,8))
        if k<.22: o.append(f'str.w r1,[r7,#{off}]')
        elif k<.34: o.append(f'strd r1,r2,[r7,#{off}]')
        elif k<.46: o.append(f'ldr.w r3,[r7,#{off}]')
        elif k<.52: o.append(f'ldrd r3,r5,[r7,#{off}]')
        elif k<.66: o.append(f'push.w {regs(n)}')
        elif k<.80: o.append(f'pop.w {regs(n)}')
        else: o+=['nop']*R.randint(1,20)
    d=sum(4*len(x.split('{')[1].split(',')) *(1 if 'push' in x else -1) for x in o if '{' in x)
    return ';'.join(o)+';',d
for i in range(300):
    b,d=mk(i); p=4*R.randint(0,7)
    # the stack is in the middle of the same area; r7 is set from it, then moved to r12's place
    C.append(case(('hold',i),b.replace('r7','lr') ,'axi',128+p,sp=True,setup='mov lr,sp; sub.w lr,lr,#64;'))
a,f=measure(C,'hold')
d=[g(f[k])-g(a[k]) for k in a]
if 'dry' not in sys.argv: print('exact',d.count(0),'within 1',sum(abs(x)<2 for x in d),'error',sum(map(abs,d)),'worst',max(d,key=abs),'of',len(d))
if 'show' in sys.argv:
    src={c[0]:c[1] for c in C}; import re
    for k,x in sorted(zip(a,d),key=lambda z:-abs(z[1]))[:16]:
        b=re.search(r'ldr\.w r4,\[r0\]; (.*?) ldr\.w lr',src[k]).group(1); off=re.search(r'ldr.w r2,=(0x\w+)',src[k]).group(1)
        b=re.sub(r'(nop;)+',lambda m:f' {len(m.group(0))//4}n;',b); print(x,g(a[k]),off[-3:],b)
