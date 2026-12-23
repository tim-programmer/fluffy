# SPDX-License-Identifier: Apache-2.0
"""random loops for the fetch model: widths, alignment, branch kinds"""
import random
from port import T
R=random.Random(7)
S=[]
for i in range(110):
    al=R.randrange(4); body=[]
    for _ in range(R.randrange(1,8)):
        body.append(R.choice(['nop','nop.w','nop.w','adds r2,#1','add.w r3,r3,#1','nop','ldr.w r5,[r12]','nop.w']))
    k=R.random(); mid=''
    if k<.35:  # a forward branch inside
        p=R.randrange(len(body)+1); body.insert(p,R.choice(['b.n','b.w'])+f' @m;{"nop;"*R.randrange(0,5)}@m:')
    b=';'.join(body); b=b.replace('@m',f'@m')
    for n in (3,11):
        S.append((f'{i}|{n}|{al}|'+b.replace(';',' ')[:60],T(f'r{i}_{n}',0x20001000,f'movs r1,#{n};b.w @t;.balign 8;{"nop;"*al}@t: {b};subs r1,#1;bne{R.choice([".n",".w"])} @t'),300))
