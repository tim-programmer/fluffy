# SPDX-License-Identifier: Apache-2.0
import ax,pickle,sys
from multi import mrun
from collections import Counter
DIV='mvn r2,#0;movs r5,#1;udiv r5,r2,r5;udiv r5,r2,r5;orr r5,r5,#1;udiv r5,r2,r5;orr r5,r5,#1;udiv r5,r2,r5;add r2,r5,#1;b.w @s;.balign 32;'
def S1(i,o,b,stall):
    u=f'q{i}'; b=b.replace('@','.L'+u)
    if stall=='div': lead,at,ins=DIV.replace('@','.L'+u)+f'.rept {(o-2)%16}; nop; .endr; .L{u}s: ',o,'dsb'
    else: lead,ins=f'nop;nop;b.w .L{u}s;.balign 32; .rept {(o-2)%16}; nop; .endr; .L{u}s: ','isb'
    return (f'push {{r2,r4-r7,r9}}; ldr r9,=0xe0001004; movs r7,#5; mov r3,r6; b.w .{u}o; .ltorg; .balign 32; .{u}o: {lead} {ins}; ldr r4,[r9]; {b}; ldr r5,[r9]; subs r5,r5,r4; str r5,[r8],#4; .rept 24; nop; .endr; subs r7,#1; bne.w .{u}o; pop {{r2,r4-r7,r9}}')
def go(B,stall,fl=False,size=640):
    S=[(k,S1(i,o,b,stall),size) for i,(k,(o,b)) in enumerate(B.items())]
    m=lambda t:Counter(t[1:]).most_common(1)[0][0]
    c=mrun(S,5,fl); return {k:m(c[k]) for k in B}
K=(0,2,4,6,8,10,12,14); N=range(0,25)
if __name__=='__main__':
    for st in ('div','isb'):
        B={f'{w}|{k}|{n}':(k,(w+';')*n) for w in ('nop','nop.w') for k in K for n in N}
        R=go(B,st); pickle.dump(R,open(f'ax3{st}.pkl','wb'))
        for w in ('nop','nop.w'):
            for k in K: print(f'{st} {w:5}|{k:2}',*(f'{R[f"{w}|{k}|{n}"]:3}' for n in N))
