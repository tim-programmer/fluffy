# SPDX-License-Identifier: Apache-2.0
# ex.case(key, ...): cycles from before an SVC to its handler's first instruction, and from its last to after the return
import fastrun
from collections import Counter
PL={'itcm':0xF000,'dtcm':0x20008000,'axi':0x24014000}; HA={'itcm':0xE800,'axi':0x24015000}; SP={'dtcm':0x2000F000,'axi':0x24013000}
N=[0]
def case(key,off=0,hoff=0,pre='',post='',hb='nop;nop;nop;nop;',vt='axi',sp='dtcm',sub=0,setup='',ret='bx lr;',hat=None,trig='svc 0;',h2=None,fin='',last=''):
    N[0]+=1; u=f'x{N[0]}'
    cp='' if hat is None else f'ldr r3,=.LH{u}; ldr r5,={HA[hat]+2*hoff}; movw r2,#512; 7: ldr r1,[r3],#4; str r1,[r5],#4; subs r2,#4; bgt 7b; '
    vec=f'.LH{u}+1' if hat is None else HA[hat]+2*hoff+1
    v2='' if h2 is None else f'ldr r3,=.LJ{u}+1;'
    assert hb.count(";")+ret.count(";")<230; return (key,f'''push {{r0-r7,r9-r11,lr}}; ldr r7,={PL[vt]}; ldr r3,=0x24008000; movs r2,#16
.Lq{u}: ldr r5,[r3],#4; str r5,[r7],#4; subs r2,#1; bne .Lq{u}; subs r7,#64; {cp} ldr r3,={vec}; str r3,[r7,#44]; {v2} str r3,[r7,#56]; ldr r3,=0xe000ed08; str r7,[r3]; mov r10,sp; ldr r3,={SP[sp]-sub}; mov sp,r3; dsb; isb; mov.w r6,#5; mov.w r11,#7; mov.w r9,r8; {setup} b.w .Lc{u}
.ltorg
.balign 32
{"nop;"*hoff}
.LH{u}: ldr.w r4,[r0]; {hb} ldr.w r5,[r0]; {ret}
.LK{u}:
.balign 32
.LJ{u}: {h2 or 'bx lr;'}
.balign 32
.Lc{u}: dsb; {"nop;"*14}; {"nop;"*off} isb; ldr.w r1,[r0]; {pre} {trig} {post} ldr.w r12,[r0]; dsb; sub.w r4,r4,r1; sub.w r12,r12,r5; str.w r4,[r8],#4; str.w r12,[r8],#4; dsb; {last} {"nop;"*24} subs r6,#1; bne.w .Lc{u}; {fin} mov sp,r10; ldr r7,=0x24008000; ldr r3,=0xe000ed08; str r7,[r3]; dsb; isb; pop {{r0-r7,r9-r11,lr}}; b.w .Le{u}
.ltorg
.Le{u}:''',700)
def er(t):
    f=lambda v:(Counter(v[2:]).most_common(1)[0][0],'' if len(set(v[2:]))==1 else '~')
    return f(t[0::2]),f(t[1::2])
def show(C,name):
    a,f=fastrun.measure(C,10,name); last=None; tot=0
    for k in a:
        (be,x),(br,y)=er(a[k]); (me,_),(mr,_)=er(f[k]); tot+=abs(me-be)+abs(mr-br)
        if k[0]!=last: print(f'\n{k[0]:26}',end=''); last=k[0]
        print(f' {k[-1] if len(k)>1 else ""}:{be}{x}/{br}{y}'+f'({me-be:+d}/{mr-br:+d})'.replace('+0','0'),end='')
    print('\ntotal error',tot,'over',len(a))
