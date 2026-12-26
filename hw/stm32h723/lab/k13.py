# SPDX-License-Identifier: Apache-2.0
"""Lines of AXI SRAM that miss the data cache, in its first 128 KB and in the rest: 1 to 8 loads and 2 to 9 stores, a
line each, with the cache off and on, begun 0 to 3 cycles later. With CLOCK=1 the first 128 KB take 2 cycles more a line."""
from kc import *
ld=lambda n,r=3: f'ldr.w r{r},[r6,#{n}]\n'; st=lambda n,r=3: f'str.w r{r},[r6,#{n}]\n'
C=[]
for nm,b in (('A',0x2401c000),('A2',0x24018800+0x4000),('B',0x24020000),('C',0x24030000),('D',0x24040000)):
    for on in (0,1):
        for ph in range(4):
            p=[]
            for i,n in enumerate((1,2,3,4,8)): p+=[at(b+0x400*i),SYNC+'movs r5,#1\n'+'adds r5,#1\n'*ph+time(''.join(ld(32*j) for j in range(n))).replace(SYNC,'',1)]
            for i,n in enumerate((2,4,8,9)): p+=[at(b+0x1400+0x400*i),SYNC+'movs r5,#1\n'+'adds r5,#1\n'*ph+time(''.join(st(32*j) for j in range(n))+'dsb\n').replace(SYNC,'',1)]
            C.append(((nm,on,ph),case(p,on),2500))
if __name__=='__main__':
    fl,runs=go(C,'k13',45000)
    for k in fl: print(k,*(' '.join(f'{x:4}' for x in r[k][:9])+' |' for r in runs+[fl]))
