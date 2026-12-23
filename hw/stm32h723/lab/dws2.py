# SPDX-License-Identifier: Apache-2.0
from multi import mrun
no=lambda k:'nop;'*k
def T(uid,pre,body):
    # timer read well before (6 nops), so only the stream matters
    return f'push {{r2,r4-r7,r9}}; ldr r9,=0xe0001004; movs r7,#5; mov r3,r6; .balign 8; .{uid}o: nop;nop;nop;nop; ldr r4,[r9]; nop;nop;nop; nop;nop;nop;nop;nop;nop;nop;nop; {pre} {body.replace("@","."+uid)}; nop; nop;nop;nop;nop;nop;nop;nop; ldr r5,[r9]; subs r5,r5,r4; str r5,[r8],#4; '+no(24)+f' subs r7,#1; nop;nop;nop;nop;nop;nop; bne.w .{uid}o; pop {{r2,r4-r7,r9}}'
B={}
for q in range(4):
    for n in range(1,17): B[f'straight{q} w {n:2}']=(no(q),'.rept %d;nop.w;.endr'%n)
for a in range(4):
    for n in range(1,9): B[f'wb al{a} {n}']=('',';'.join([f'b.w @{0}']+[f'.balign 8;{no(a)}@{i}:nop.w;b.w @{i+1}' for i in range(n)])+f';.balign 8;@{n}:')
    for n in range(1,9): B[f'wwb al{a} {n}']=('',';'.join([f'b.w @{0}']+[f'.balign 8;{no(a)}@{i}:nop.w;nop.w;nop.w;b.w @{i+1}' for i in range(n)])+f';.balign 8;@{n}:')
    for n in range(1,9): B[f'loop3 al{a} {n}']=(f'movs r2,#{n};',f'b.w @0; .balign 8;{no(a)} @0: nop.w; subs r2,#1; bne.n @0')
    for n in range(1,9): B[f'strb loop al{a} {n}']=(f'mov r1,r3;add r2,r3,#{n};',f'b.w @0; .balign 8;{no(a)} @0: strb.w r4,[r1],#1; cmp r2,r1; bne.n @0')
S=[(k,T(f'x{i}',*v),300) for i,(k,v) in enumerate(B.items())]
if __name__=='__main__':
    c=mrun(S,5); f=mrun(S,5,True)
    G={}
    for k in B: G.setdefault(k.rsplit(' ',1)[0].rstrip(),[]).append((c[k][4],f[k][4]))
    for g,v in G.items(): print(f'{g:15} chip {[x[0] for x in v]}','' if all(a==b for a,b in v) else f'\n{"":15} fluf {[x[1] for x in v]}')
