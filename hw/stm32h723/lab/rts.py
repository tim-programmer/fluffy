# SPDX-License-Identifier: Apache-2.0
from srt import timed
from lab import run
from flf import frun
from collections import Counter
sub={'bx':'bx lr','pop':'push {r4,lr};nop;nop;nop;nop;nop;nop;pop {r4,pc}','pop1':'push {lr};nop;nop;nop;nop;nop;nop;pop {pc}','pop4':'push {r4,r5,r6,lr};nop;nop;nop;nop;nop;nop;pop {r4,r5,r6,pc}','pop+bx':'push {r4,lr};nop;nop;nop;nop;nop;nop;pop.w {r4,lr};bx lr','ldr':'str lr,[sp,#-4]!;nop;nop;nop;nop;nop;nop;ldr pc,[sp],#4','popbx+4':'push {r4,lr};nop;nop;nop;nop;nop;nop;pop.w {r4,lr};nop;nop;nop;nop;nop;nop;nop;nop;bx lr'}
S=[]
for p,b in sub.items():
    for al in (0,2):
        for n in range(0,13):
            S.append((f'{p}|{al}|{n}',timed('a','nop','nop;'*al+'bl 72f;'+'nop.w;'*n+f'b.w 73f;.balign 8;72: {b};.balign 8;73: ')))
if __name__=='__main__':
    c=run(S,5); f=frun(S,5); m=lambda t:Counter(t[1:]).most_common(1)[0][0]
    for p in sub:
        for al in (0,2):
            a=[m(c[f'{p}|{al}|{n}']) for n in range(13)]; b=[m(f[f'{p}|{al}|{n}']) for n in range(13)]
            print(f'{p:7}|{al}',a,'' if a==b else f'\n   fluffy {b}')
