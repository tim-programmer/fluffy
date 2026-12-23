# SPDX-License-Identifier: Apache-2.0
# AXI data accesses against line reads: access(es), then n wide nops, over several places in the line
import sys
from multi import mrun
from ax3 import S1
from collections import Counter
A={'none':'nop.w','str':'str.w r2,[r6]','str2':'str.w r2,[r6];str.w r2,[r6,#4]','str4':'str.w r2,[r6];str.w r2,[r6,#4];str.w r2,[r6,#8];str.w r2,[r6,#12]','ldr':'ldr.w r2,[r6]','ldr2':'ldr.w r2,[r6];ldr.w r2,[r6,#4]'}
N=(0,2,4,6,8,10,12,14,16,20,24)
B={f'{a}|{k}|{n}':(k,'ldr r6,=0x24017000;dsb;' [:0]+b+';'+'nop.w;'*n) for a,b in A.items() for k in (0,4,8,12) for n in N}
P='ldr r6,=0x24017000;'
def mk(i,o,b):
    s=S1(i,o,b,'isb'); return s.replace('mov r3,r6;','mov r3,r6; push {r6}; ldr r6,=0x24017000; nop;',1).replace('pop {r2,r4-r7,r9}','pop {r6}; pop {r2,r4-r7,r9}')
if __name__=='__main__':
    S=[(k,mk(i,o,b),720) for i,(k,(o,b)) in enumerate(B.items())]
    m=lambda t:Counter(t[1:]).most_common(1)[0][0]
    c=mrun(S,5); f=mrun(S,5,True)
    for a in A:
        for k in (0,4,8,12):
            x=[m(c[f'{a}|{k}|{n}']) for n in N]; y=[m(f[f'{a}|{k}|{n}']) for n in N]
            print(f'{a:5}{k:3}',*(f'{v:3}' for v in x),' | ',*(f'{v:3}' for v in y),'' if x==y else '<<')
