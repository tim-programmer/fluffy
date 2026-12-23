# SPDX-License-Identifier: Apache-2.0
from srt import timed
from lab import run
from flf import frun
S=[]
for n,b in {'ldr post':'str lr,[sp,#-4]!;{}ldr pc,[sp],#4','ldr imm':'str lr,[sp,#-4]!;{}add sp,#4;ldr pc,[sp,#-4]','ldr reg':'str lr,[sp,#-4]!;{}add sp,#4;mov r1,sp;movs r2,#0;sub r1,#4;ldr pc,[r1,r2]','pop':'push {{lr}};{}pop {{pc}}'}.items():
    for k in (0,2,6,10):
        S.append((f'{n} {k}',timed('a','nop','bl 72f;nop;b.w 73f;.balign 8;72: '+b.format('nop;'*k)+';.balign 8;73: ')))
if __name__=='__main__':
    c=run(S,4); f=frun(S,4)
    for x in S: print(f'{x[0]:12}',c[x[0]],f[x[0]])
