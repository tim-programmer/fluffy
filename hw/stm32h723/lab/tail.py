# SPDX-License-Identifier: Apache-2.0
from srt import timed
from lab import run
from flf import frun
PRE='sub sp,#20; ldr r0,=0x20000e14; mov r8,sp; str r8,[r0]'
SP='ldr r0,=0x20000e14; ldr r0,[r0]; mov sp,r0; add sp,#20'
br=lambda n,off:''.join(f'b.w 7{i}f; .balign 32; .rept {off}; nop; .endr; 7{i}: ' for i in range(n))
S=[('empty',timed('a','nop','')),('nop4',timed('a','nop','nop;nop;nop;nop'))]
for n in (1,2,3):
    for off in (0,1,3): S.append((f'b x{n} off{off}',timed('a','nop',br(n,off)+'nop')))
S+=[('sp',timed('a',PRE,SP)),('nop8 sp',timed('a',PRE,'nop;'*8+SP)),('nop40 sp',timed('a',PRE,'nop;'*40+SP)),('b x3 off3 sp',timed('a',PRE,br(3,3)+'nop;'+SP)),
 ('mov sp only',timed('a','sub sp,#20;mov r8,sp','mov sp,r8; add sp,#20')),
 ('2 lit',timed('a','nop','ldr r1,=0x20000e14; ldr r0,=0x20000e18')),('1 lit',timed('a','nop','ldr r1,=0x20000e14')),
 ('lit;b',timed('a','nop','ldr r1,=0x20000e14;'+br(1,3)+'nop')),('lit;b;b',timed('a','nop','ldr r1,=0x20000e14;'+br(2,3)+'nop')),('b;lit;b;b',timed('a','nop',br(1,2)+'ldr r1,=0x20000e14;'+br(2,3)+'nop'))]
S=[(n,b.replace('71:','71:').replace('70f','70f')) for n,b in S]
if __name__=="__main__":
  c=run(S,4); f=frun(S,4)
  for n,_ in S: print(f'{n:18}',c[n],f[n] if c[n]!=f[n] else '')
