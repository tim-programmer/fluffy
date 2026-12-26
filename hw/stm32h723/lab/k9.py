# SPDX-License-Identifier: Apache-2.0
"""Exceptions with both caches on, where what they need is not in them, that chain, and with floating-point state. Used as
k8.py, whose letters these are. What is dropped before an exception or in its handler is so in each of the five passes."""
from k8 import *
def reg(r,v): return f'movw {r},#{v&0xffff}; movt {r},#{v>>16};'
ALL=reg('r2',0xE000EF50)+'movs r3,#0; str r3,[r2]; dsb; isb;'                       # The instruction cache.
def drop(a,b): return reg('r2',0xE000EF70)+f'{a}; str r3,[r2]; {b}; str r3,[r2]; dsb;'    # Two lines of data, cleaned too.
FRAME=drop('mov r3,sp','add.w r3,sp,#31'); BEFORE=drop('sub.w r3,sp,#32','sub.w r3,sp,#1')
EAGER=reg('r3',0xE000EF34)+'mov.w r4,#0x80000000; str r4,[r3]; dsb; isb;'; LAZY=reg('r3',0xE000EF34)+'mov.w r4,#0xC0000000; str r4,[r3];'
KINDS={'bx only':dict(hb=''),'no code before':dict(last=ALL),'no code after':dict(hb=ALL),'ditto, 40 nop':dict(hb=ALL+'nop;'*40)}
for n,sub in (('0',0),('8',24),('16',16),('24',8)):
    KINDS[f'+{n} no frame before']=dict(last=BEFORE,sub=sub)
    KINDS[f'+{n} no frame after']=dict(hb=FRAME,sub=sub)
    KINDS[f'+{n} neither after']=dict(hb=FRAME+ALL,sub=sub)
KINDS.update({'chain':dict(hb='nop;'*4+'str.w r11,[r7]; dsb;',h2='nop; nop; bx lr;'),'push pop':dict(hb='push {r0-r3}; nop; nop; pop {r0-r3};'),
 'push then bx':dict(ret='push {r0-r3}; add sp,#16; bx lr;'),'stores to 4 lines':dict(hb=''.join(f'str r2,[sp,#-{64+32*i}];' for i in range(4))),
 'store to frame':dict(ret='str r2,[sp,#8]; bx lr;'),'dsb':dict(ret='dsb; bx lr;'),
 'fp used':dict(basic=0,hb='vmov.f32 s1,s2; nop;'),'fp eager':dict(basic=0,setup=EAGER,fin_=LAZY)})
def cases():
    out=[]
    for p in PLACES:
        for n,k in KINDS.items():
            if 'frame' in n and p[2]=='T' and n[0]=='+': continue
            k=dict(k); fin=k.pop('fin_',''); c=case(f'{"".join(p)}|11|{n}',1,1,**{**place(*p),**k})
            out.append((c[0],c[1].replace('mov sp,r10;',fin+'mov sp,r10;',1),c[2]+100))
    return out
if __name__=='__main__': main('k9',cases)
