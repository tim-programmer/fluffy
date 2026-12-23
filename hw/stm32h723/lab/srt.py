# SPDX-License-Identifier: Apache-2.0
from frag import *
import sys
def timed(uid,prep,call):
    """cycles of `call` alone; r11 holds the start"""
    return (f'{SAVE}; push {{r2-r7}}; mov r3,lr; push {{r2,r3}}; {prep}; ldr r0,=0xe0001004; dsb; nop;nop;nop;nop; ldr r11,[r0]; {call}; '
            f'ldr r0,=0xe0001004; ldr r3,[r0]; sub r3,r3,r11; ldr r0,=0x20000e00; str r3,[r0]; pop {{r2,r3}}; mov lr,r3; pop {{r2-r7}}; {REST}; ldr r0,=0x20000e00; movs r1,#0; dsb')
def gen(n,seed): return f'ldr r2,=1664525; ldr r5,=1013904223; ldr r4,={seed}; ldr r3,=0x20001008; movs r6,#{n}; 77: mla r4,r2,r4,r5; str r4,[r3],#4; subs r6,#1; bne 77b'
def sort(uid,n,seed): return timed(uid,gen(n,seed),f'movs r0,#0; movs r1,#{n-1}; bl .LF{uid}_8000; b.w .Le{uid}; '+frag(0x8000,0x8098,uid,{0x8008:'ldr r6,=0x20001008'})+f'; .Le{uid}: ')
if __name__=='__main__':
    S=[(f'n{n}s{s}',sort(f'n{n}s{s}',n,s*7919+1)) for n in (1,2,3,4,5,6,8,12,16,32,64,100) for s in (1,2,3)]
    show('sort',S,5)
