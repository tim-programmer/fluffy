# SPDX-License-Identifier: Apache-2.0
# one transfer alone, by its place in a line, and what it takes until a result is used
from mt import *
C=[]
for mem in ('dtcm','axi'):
    for off in range(0,32,4): C.append(case((f'{mem} none',off),'nop;',mem,off))
    for n in range(1,9):
        for off in range(0,32,4): C.append(case((f'{mem} ldm{n}',off),f'ldm.w r7,{regs(n)};' if n>1 else 'ldr.w r1,[r7];',mem,off))
    for n in (2,5,8):
        for off in range(0,32,4): C.append(case((f'{mem} pop{n}',off),f'pop.w {regs(n)};',mem,off,sp=True))
    for n in range(1,9):
        for off in range(0,32,4): C.append(case((f'{mem} stm{n}',off),f'stm.w r7,{regs(n)};' if n>1 else 'str.w r1,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} ldrd',off),'ldrd r1,r2,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} strd',off),'strd r1,r2,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} vldr s',off),'vldr s0,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} vldr d',off),'vldr d0,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} vstr s',off),'vstr s0,[r7];',mem,off))
    for off in range(0,32,4): C.append(case((f'{mem} vstr d',off),'vstr d0,[r7];',mem,off))
    for n in (1,2,3,4,8,16):
        for off in range(0,32,4): C.append(case((f'{mem} vldm s{n}',off),f'vldm r7,{{s0-s{n-1}}};' if n>1 else 'vldm r7,{s0};',mem,off))
        for off in range(0,32,4): C.append(case((f'{mem} vstm s{n}',off),f'vstm r7,{{s0-s{n-1}}};' if n>1 else 'vstm r7,{s0};',mem,off))
a,f=measure(C,'m1'); rows(a,f)
