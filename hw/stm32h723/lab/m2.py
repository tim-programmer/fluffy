# SPDX-License-Identifier: Apache-2.0
# sequences of transfers, columns are gaps in NOPs, places in a line or counts
from mt import *
C=[]; K=(0,1,2,3,4,6,8,12,16,24,40,64,90,120,150,200); no=lambda k:'nop;'*k
for n in (1,2,3,4,8):
    for off in (0,4,8,20):
        for k in K: C.append(case((f'push{n} k pop{n} @{off}',k),f'push.w {regs(n)};{no(k)} pop.w {regs(n)};' if n>1 else f'push.w {{r1}};{no(k)} pop.w {{r1}};','axi',off,sp=True))
for off in (0,4,16): # the pop reads another line than the push wrote
    for k in K: C.append(case((f'stm4 k ldm4 other line @{off}',k),f'stm.w r7,{regs(4)}; {no(k)} add.w r2,r7,#128; ldm.w r2,{{r1,r3,r5,r9}};','axi',off))
for k in K: C.append(case(('str k ldm4 other line',k),f'str.w r1,[r7]; {no(k)} add.w r2,r7,#128; ldm.w r2,{{r1,r3,r5,r9}};','axi',0))
for k in K: C.append(case(('str k ldr other line',k),f'str.w r1,[r7]; {no(k)} ldr.w r2,[r7,#128];','axi',0))
for k in K: C.append(case(('str k ldr word',k),f'str.w r1,[r7]; {no(k)} ldr.w r2,[r7];','axi',0))
for k in K: C.append(case(('str k ldrd',k),f'str.w r1,[r7]; {no(k)} ldrd r2,r3,[r7];','axi',0))
for k in K: C.append(case(('strd k ldrd',k),f'strd r1,r2,[r7]; {no(k)} ldrd r2,r3,[r7];','axi',0))
for k in K: C.append(case(('strd k ldm2',k),f'strd r1,r2,[r7]; {no(k)} ldm.w r7,{{r2,r3}};','axi',0))
for k in K: C.append(case(('strd k ldr',k),f'strd r1,r2,[r7]; {no(k)} ldr.w r2,[r7];','axi',0))
for n in (1,2,3,4,5,8):
    for m in (2,3):
        for off in range(0,32,4): C.append(case((f'ldm{n} x{m}',off),(f'ldm.w r7,{regs(n)};' if n>1 else 'ldr.w r1,[r7];')*m,'axi',off))
for n in (1,2,3,4,8):
    for off in (0,4,16):
        for m in range(1,13 if n<8 else 9): C.append(case((f'push{n} xm @{off}',m),(f'push.w {regs(n)};' if n>1 else 'push.w {r1};')*m,'axi',off,sp=True))
for n in (2,3,4,8):
    for r in range(n):
        for k in (0,1,2): C.append(case((f'ldm{n} use r{r}',k),f'ldm.w r7,{regs(n)}; {no(k)} add.w lr,{RL[r]},#1; add.w lr,lr,#1;','axi',0))
for off in (0,4,20,28):
    for k in range(6): C.append(case((f'ldm4 adds @{off}',k),f'ldm.w r7,{regs(4)}; {"add.w lr,lr,#1;"*k}','axi',off))
a,f=measure(C,'m2'); rows(a,f)
