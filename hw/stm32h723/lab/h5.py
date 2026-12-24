# SPDX-License-Identifier: Apache-2.0
# one SVC after another, each storing two results to AXI SRAM, as in split.inc: the time to the last handler and back.
# k: how many come before it, o: NOPs before it in its line. All but the stack is in AXI SRAM
import ex,sys,fastrun
def smp(o): return '.balign 32;'+'nop;'*o+'ldr r7,[r0]; svc 0; ldr r3,[r0]; subs r7,r4,r7; subs r3,r3,r4; str r7,[r11],#4; str r3,[r11],#4;'
O=(0,1,2,3,4,5,6,7,8,10,12); C=[]
for hat in ('axi','itcm'):
    for k in range(0,17):
        for o in O:
            c=ex.case((hat,k,o),pre='movw r11,#0xd400; movt r11,#0x2401;'+''.join(smp(i%8) for i in range(k))+'.balign 32;'+'nop;'*o,hb='@',vt='axi',hat=hat,sp='dtcm')
            t=c[1].replace('@ ldr.w r5,[r0]; bx lr;','movs r2,#0; bx lr;').replace('sub.w r12,r12,r5;','sub.w r12,r12,r14;'); t=t.replace('sub.w r4,r4,r1; sub.w r12,r12,r14;','sub.w r12,r12,r4; sub.w r4,r4,r1;'); assert '@' not in t and 'r14' not in t
            C.append((c[0],t,900+64*k))
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'h5')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}; d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]
    print('exact',sum(x==0 for x in d),'of',len(d),'error',sum(map(abs,d)),'unsteady',sum(A[k][i][1]!='' for k in a for i in (0,1)))
    for hat in ('axi','itcm'):
        for k in range(17): print(f'{hat:4} {k:2}',' '.join(f'{A[hat,k,o][0][0]:4}{F[hat,k,o][0][0]-A[hat,k,o][0][0] or ".":>3}/{F[hat,k,o][1][0]-A[hat,k,o][1][0] or ".":>2}' for o in O))
