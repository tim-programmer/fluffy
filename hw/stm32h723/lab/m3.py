# SPDX-License-Identifier: Apache-2.0
from mt import *
C=[]; no=lambda k:'nop;'*k
K=(0,2,8,24,64,120,200,240,256,270,300,400)
for n in (4,5,6,7,8):
    for off in range(0,32,4):
        for k in (0,1,2,4,8,16,40,120): C.append(case((f'push{n} k pop{n} @{off}',k),f'push.w {regs(n)};{no(k)} pop.w {regs(n)};','axi',off,sp=True))
for off in (0,16):
    for n,m in ((8,4),(8,2),(6,4),(4,2),(5,2)):
        for k in (0,1,2,4,8,16,40,120): C.append(case((f'stm{n} k ldm{m} @{off}',k),f'stm.w r7,{regs(n)};{no(k)} ldm.w r7,{regs(m)};','axi',off))
    for k in (0,1,2,4,8,16,40,120): C.append(case((f'stm8 k ldm4 of last @{off}',k),f'stm.w r7,{regs(8)};{no(k)} add.w lr,r7,#16; ldm.w lr,{regs(4)};','axi',off))
    for k in (0,1,2,4,8,16,40,120): C.append(case((f'stm8 k ldr last @{off}',k),f'stm.w r7,{regs(8)};{no(k)} ldr.w r1,[r7,#28];','axi',off))
    for k in (0,1,2,4,8,16,40,120): C.append(case((f'stm8 k ldr first @{off}',k),f'stm.w r7,{regs(8)};{no(k)} ldr.w r1,[r7];','axi',off))
for k in K: C.append(case(('str k ldr other line',k),f'str.w r1,[r7]; {no(k)} ldr.w r2,[r7,#128];','axi',0))
for k in K: C.append(case(('strd k ldr other line',k),f'strd r1,r2,[r7]; {no(k)} ldr.w r2,[r7,#128];','axi',0))
for k in K: C.append(case(('stm8 k ldr other line',k),f'stm r7,{regs(8)}; {no(k)} ldr.w r2,[r7,#128];','axi',0))
for k in K: C.append(case(('str dtcm k ldr axi',k),f'str.w r1,[sp,#-8]; {no(k)} ldr.w r2,[r7,#128];','axi',0))
for n in (2,3,4,5,6,8):
    for off in (0,4,8,16):
        for m in range(1,17): C.append(case((f'stmia{n}! xm @{off}',m),f'stmia.w r7!,{regs(n)};'*m,'axi',off))
for n in (2,3,4,5,6,8):
    for off in (0,4,8,16):
        for m in range(1,17): C.append(case((f'push{n} xm @{off}',m),f'push.w {regs(n)};'*m,'axi',off,sp=True))
for n in (4,8):
    for m in range(1,17): C.append(case((f'stm{n} same',m),f'stm.w r7,{regs(n)};'*m,'axi',0))
a,f=measure(C,'m3'); rows(a,f)
