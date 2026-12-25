# SPDX-License-Identifier: Apache-2.0
# The split probe's SVCs as they stand there (split.inc), with the stack at several addresses, and at the end of DTCM (H) or 8 bytes
# below it (L) with other offsets before the last. Of the last: when it starts, its entry and its return. With LABAXI=1, as the probe
import ex,sys,fastrun
from collections import Counter
N=[0]
def split(o): return '.balign 32;'+'nop;'*o+'ldr r1,[r0]; svc 7; ldr r3,[r0]; subs r1,r7,r1; subs r3,r3,r7;'
def keep(u,a,b): return f'ldr r3,={a:#x}; ldr r5,={b:#x}; mov.w r2,#256; .Lk{u}: ldr r1,[r3],#4; str r1,[r5],#4; subs r2,#4; bne .Lk{u};'
# what is T: its start and return, E: its entry and return; fp: whether frames have room for floating-point registers, as the ROM leaves it
def case(key,offs,sp,what,fp,pad=''):
    N[0]+=1; u=f'e{N[0]}'; last=len(offs)-1
    body=''.join((pad if i==last else '')+split(o)+('str r1,[r12],#4; str r3,[r12],#4;' if i<last else '') for i,o in enumerate(offs))
    out='mov r12,r3;' if what=='E' else 'subs r7,r7,r1; subs r1,r7,r5; mov r12,r3;'
    # The lab's own stack is at the end of DTCM too: keep what is there meanwhile.
    return (key,f'''push {{r0-r7,r9-r11,lr}}; ldr r7,={ex.PL['axi']}; ldr r3,=0x24008000; movs r2,#16
.Lq{u}: ldr r5,[r3],#4; str r5,[r7],#4; subs r2,#1; bne .Lq{u}; subs r7,#64; ldr r3,=.LH{u}+1; str r3,[r7,#44]; ldr r3,=0xe000ed08; str r7,[r3]; mov r10,sp; {keep(u+'a',0x2001ff00,0x20006000)} ldr r3,={sp:#x}; mov sp,r3; dsb; isb; mov.w r6,#5; b.w .Lc{u}
.ltorg
.balign 32
.LH{u}: ldr.w r7,[r0]; movs r2,#0; bx lr;
.balign 32
.Lc{u}: movw r12,#0xd400; movt r12,#0x2401; dsb; {"nop;"*24} isb; {"nop;"*8} mov.w r4,#{4 if fp else 0}; msr control,r4; isb; ldr.w r5,[r0]; {body} dsb; {out} str.w r1,[r8],#4; str.w r12,[r8],#4; dsb; {"nop;"*24} subs r6,#1; bne.w .Lc{u}; {keep(u+'b',0x20006000,0x2001ff00)} mov.w r4,#0; msr control,r4; isb; mov sp,r10; ldr r7,=0x24008000; ldr r3,=0xe000ed08; str r7,[r3]; dsb; isb; pop {{r0-r7,r9-r11,lr}}; b.w .Le{u}
.ltorg
.Le{u}:''',1050+64*len(offs)+2*pad.count(';'))
SPS=(0x20020000,0x2001fff8,0x2001ffe0,0x2001ff80,0x2001f000,0x20018000,0x20010000,0x2000f000,0x20008000,0x20004000)
O=[(a,b,2) for a,b in ((0,0),(0,1),(2,1),(4,1),(6,1),(6,3),(6,5),(6,7),(8,7),(10,7),(12,7),(14,7),(14,9))]
LATER='.balign 32;'+'adds r4,#1;'*6+'nop;'*10
C=[case((f'{s:x}',f'pad{p}',3,fp,w),range(4),s,w,fp,LATER if p else '') for s in SPS for p in (0,1) for fp in (0,1) for w in 'TE']
C+=[case((m,o,d,fp,w),(*o,d),s,w,fp) for o in O for d in (0,3) for fp in (0,1) for m,s in (('L',0x2001fff8),('H',0x20020000)) for w in 'TE']
def sh(v):
    f=lambda x:Counter(x[2:]).most_common(1)[0][0]
    return f(v[0::2]),f(v[1::2])
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'e1'); A={k:sh(a[k]) for k in a}; F={k:sh(f[k]) for k in a}
    print('exact',sum(A[k]==F[k] for k in a),'of',len(a),'error',sum(abs(x-y) for k in a for x,y in zip(A[k],F[k])))
    if 'q' not in sys.argv:
        for k in a:
            if k[-1]=='T': e=k[:-1]+('E',); b,m=(A[k][0],*A[e]),(F[k][0],*F[e]); print(*k[:-1],'|',*b,'|',*(y-x or '.' for x,y in zip(b,m)))
