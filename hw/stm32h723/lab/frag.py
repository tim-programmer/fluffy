# SPDX-License-Identifier: Apache-2.0
"""Real loops from the mixed benchmark: chip and Fluffy, per iteration count."""
import re,subprocess,sys
from lab import run
from flf import frun
import os; ROOT=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'../../..'))
ELF=ROOT+'/build/gcc/tests/stm32h723_mixed.elf'
D={}
for l in subprocess.run(['arm-none-eabi-objdump','-d','--no-show-raw-insn',ELF],capture_output=True,text=True).stdout.splitlines():
    m=re.match(r'\s+([0-9a-f]+):\t([^@;]+)',l)
    if m: D[int(m[1],16)]=m[2].strip()
OUT='.Lout'
def frag(lo,hi,uid,subst={}):
    """instructions lo..hi inclusive, branches out of range go to the end; keeps address mod 32"""
    L=[]
    for a in sorted(D):
        if lo<=a<=hi:
            t=subst.get(a,D[a]).replace('\t',' ')
            m=re.match(r'(b\S*|cbn?z) (?:(\w+), )?([0-9a-f]{4}) <',t)
            if m:
                tg=int(m[3],16); lab=f'.LF{uid}_{tg:x}' if lo<=tg<=hi else f'.LX{uid}'
                t=f'{m[1]} '+(f'{m[2]}, ' if m[2] else '')+lab
            L.append(f'.LF{uid}_{a:x}: {t}')
    return f'b.w .LS{uid}; .balign 32; .rept {(lo%32)//2}; nop; .endr; .LS{uid}: '+'; '.join(L)+f'; .LX{uid}: '
SAVE='push {r0,r1,r8-r11}'; REST='pop {r0,r1,r8-r11}'
def show(name,S,reps=4):
    c=run(S,reps); f=frun(S,reps); print(name)
    pc=pf=None
    for s in S:
        n=s[0]; x,y=c[n],f[n]
        print(f'  {n:14} chip {x} fluffy {y} diff',tuple(b-a for a,b in zip(x,y)))
if __name__=='__main__':
    S=[]
    for k in (1,2,3,4,8,16): S.append((f'inner{k}',f'{SAVE}; ldr r0,=0x20001000; mov r10,r0; movs r7,#0; movs r1,#0; movs r2,#0; '+frag(0x813a,0x814c,f'a{k}',{0x8144:f'cmp.w r2,#{16*k}'})+f'; {REST}'))
    for k in (1,2,3,4): S.append((f'row{k}',f'{SAVE}; ldr r0,=0x20001000; mov lr,lr; mov r12,r0; mov r8,r0; mov r3,lr; push {{r3}}; mov lr,r0; mov r10,r0; add r9,r0,#{2*k}; add r12,r0,#0x400; '+frag(0x8134,0x8158,f'b{k}',{0x8144:f'cmp.w r2,#64'})+f'; pop {{r3}}; mov lr,r3; {REST}'))
    show('matrix',S)
    S=[]
    for k in (1,2,3,8): S.append((f'crcbyte{k}',f'{SAVE}; ldr r0,=0x20001000; mov r12,r0; '+frag(0x8186,0x81a2,f'c{k}',{})+f'; {REST}'))
    for a in range(0x8180,0x81d4,2):
        if a in D: print(hex(a),D[a])
