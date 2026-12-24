# SPDX-License-Identifier: Apache-2.0
# the samples of batch.S as they stand there, from sample s on to sample k. T: all of it, L: the last sample alone
from mt import *
import sys
A='adds r2,#1;'; AW='add.w r2,r2,#1;'; I='adds r2,#1; adds r4,#1;'
Q=[('empty','')]+[(f'add{n}',A*n) for n in (1,2,3,4,5,6,7,8,12,15,16,17,24,32,48,64)]
Q+=[(f'add16+{o}',A*16,o) for o in (1,2,3,4,8)]+[('addw8',AW*8),('addw16',AW*16),('ind8',I*4),('ind16',I*8),('ind32',I*16)]
Q+=[(f'nop{n}','nop;'*n) for n in (1,2,4,8,16,32)]+[('mul8','muls r2,r5;'*8),('mul16','muls r2,r5;'*16),('ldr1','ldr r4,[r6];'),('ldr8','ldr r4,[r6];'*8),('ldrdep','ldr r6,[r6];'*8),('str8','str r2,[r6,#4];'*8)]
def smp(q): return '.balign 32;'+'nop;'*(q[2] if len(q)>2 else 0)+'ldr r1,[r0];'+q[1]+'ldr r3,[r0];'
ST='subs r3,r3,r1; str r3,[r12],#4;'
C=[]; K={}
for s in (0,16,24,31):
    pre='mov r10,r4; mov r11,r6; mov r6,r9; str r6,[r6]; mov r12,r7; movs r2,#1; movs r4,#2; movs r5,#3;'
    for k in range(s,len(Q)):
        b=pre+''.join(smp(q)+ST for q in Q[s:k])+smp(Q[k]); n=sum(2*q[1].count(';')+(2*q[1].count('.w'))+44 for q in Q[s:k+1])
        for t in 'TL': C.append(case((t,s,k),b+('mov r4,r10;' if t=='T' else 'mov r4,r1;')+'mov r6,r11;','axi',4*s,setup='ldr.w r9,=0x2000a000;',size=n+500))
if __name__=='__main__':
    a,f=measure(C,'c5')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    d={k:g(f[k])-g(a[k]) for k in a}
    print('exact',sum(v==0 for v in d.values()),'of',len(d),'error',sum(map(abs,d.values())),'unsteady',sum(len(set(v[2:]))>1 for v in a.values()))
    print('T per start, then L per start: board and difference')
    for k in range(len(Q)):
        print(f'{k:2} {Q[k][0]:9}','|'.join(' '.join(f'{g(a[t,s,k]):5}{d[t,s,k] or ".":>3}' if k>=s else ' '*8 for s in (0,16,24,31)) for t in 'TL'))
