# SPDX-License-Identifier: Apache-2.0
"""Streams from AXI SRAM: chip against Fluffy. The stream starts `k` halfwords into 32 aligned bytes."""
import os
os.environ['LABAXI']='1'
if os.environ.get('LABITCM'): del os.environ['LABAXI']
import re
from multi import mrun
from collections import Counter
def U(uid,k,body,pre='dsb;nop;nop;nop;nop;nop;nop;nop;nop'):
    body=body.replace('@','.L'+uid)
    return (f'push {{r2,r4-r7,r9}}; ldr r9,=0xe0001004; movs r7,#5; mov r3,r6; b.w .{uid}o; .ltorg; .balign 32; .rept {k}; nop; .endr; .{uid}o: {pre}; .balign 32; .rept {k}; nop; .endr; '
            f'ldr r4,[r9]; {body}; ldr r5,[r9]; subs r5,r5,r4; str r5,[r8],#4; .rept 24; nop; .endr; subs r7,#1; bne.w .{uid}o; pop {{r2,r4-r7,r9}}')
def go(B,size=700):
    S=[(k,U(f'q{i}',o,b),size) for i,(k,(o,b)) in enumerate(B.items())]
    m=lambda t:Counter(t[1:]).most_common(1)[0][0]
    c=mrun(S,5); f=mrun(S,5,True)
    return {k:(m(c[k]),m(f[k]),c[k]) for k in B}
if __name__=='__main__':
    N=list(range(0,17))+[20,24,28,32,40,48,64]
    B={f'{w}|{k}|{n}':(k,(w+';')*n) for w in ('nop','nop.w') for k in (0,1,2,4,6,8,12) for n in (N if w=='nop' else N[:-2])}
    R=go(B)
    for w in ('nop','nop.w'):
        for k in (0,1,2,4,6,8,12):
            ns=[n for n in N if f'{w}|{k}|{n}' in R]
            print(f'{w:5}|{k:2}',*(f'{R[f"{w}|{k}|{n}"][0]:3}' for n in ns)); print('    fluf',*(f'{R[f"{w}|{k}|{n}"][1]:3}' for n in ns))
