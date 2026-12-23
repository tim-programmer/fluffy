# SPDX-License-Identifier: Apache-2.0
"""A whole section of the phase image in the lab: chip against Fluffy."""
import os
import re,subprocess,sys,struct
import frag as F
from srt import timed
from lab import run
from flf import frun
ELF=os.environ['PHASES_ELF']  # The mixed-phases image from build-mixed.sh.
D={}; W={}
for l in subprocess.run(['arm-none-eabi-objdump','-d','--no-show-raw-insn',ELF],capture_output=True,text=True).stdout.splitlines():
    m=re.match(r'\s+([0-9a-f]+):\t([^@;]+)',l)
    if m: D[int(m[1],16)]=m[2].strip()
    m=re.match(r'\s+([0-9a-f]+):\t\.word\t(0x[0-9a-f]+)',l)
    if m: W[int(m[1],16)]=int(m[2],16)
F.D=D
def mk(uid,lo,hi,pre,sub={},post=''):
    """The pool is a copy of the image's own, in its order and with its alignment."""
    s={};use=set()
    for a,t in D.items():
        m=re.match(r'ldr(\.w)?\s+(\w+), \[pc, #(\d+)\]',t)
        if lo<=a<=hi and m:
            w=((a+4)&~3)+int(m[3]); use.add(w); s[a]=f'ldr{m[1] or ".n"} {m[2]},.Lp{uid}+{w-0x8000}'
    p=''
    if use:
        l,h=min(use)&~7,max(use)
        p=f'; b.w .Lo{uid}; .balign 8; .set .Lp{uid}, .-{l-0x8000}; '+'; '.join(f'.word {W.get(w,0):#x}' for w in range(l,h+4,4))+f'; .Lo{uid}: nop'
    return timed(uid,'sub sp,#20; '+pre+'; ldr r0,=0x20000e14; mov r8,sp; str r8,[r0]',F.frag(lo,hi,uid,{**s,**sub})+p+'; ldr r0,=0x20000e14; ldr r0,[r0]; mov sp,r0; add sp,#20'+post)
def show(S,reps=4):
    c=run(S,reps); f=frun(S,reps)
    for s in S: print(s[0],c[s[0]],f[s[0]],[a-b for a,b in zip(c[s[0]],f[s[0]])])
