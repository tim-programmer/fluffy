# SPDX-License-Identifier: Apache-2.0
"""Random exceptions with both caches on, to judge a rule by: random code before and after, in the handler, and random
places. Used as k8.py. Change SEED once it has been used to find a rule."""
import random
from k8 import *
SEED=int(os.environ.get('SEED','660001'))
def cases():
    R=random.Random(SEED+bool(os.environ.get('LABAXI'))); out=[]
    def ops(n,stack=False):
        o=''
        for _ in range(n):
            x=R.random(); w=4*R.randrange(96)
            if x<.3: o+=R.choice(('nop; ','nop.w; ','adds r2,#1; ','eor.w r2,r2,r11; ','mul r2,r2,r11; '))
            elif x<.55: o+=f'ldr.w r2,[r3,#{w}]; '
            elif x<.8: o+=f'str.w r2,[r3,#{w}]; '
            elif x<.86: o+='dsb; '
            elif stack: o+=R.choice(('push {r2,r3}; pop {r2,r3}; ','push {r0-r3}; nop; pop {r0-r3}; ','ldr r2,[sp,#8]; ','str r2,[sp,#16]; '))
            else: o+='adds r2,r2,r2; '
        return o
    for i in range(int(os.environ.get('COUNT','160'))):
        p=tuple(R.choice('AAT') for _ in range(3)); pop=R.random()<.3; body=ops(R.randint(0,14),True)
        a=dict(basic=R.random()<.6,sub=8*R.randrange(4),off=R.randrange(8),hoff=2*R.randrange(8),pre=reg('r3',A)+ops(R.randint(0,10)),post=ops(R.randint(0,6)),trig=R.choice(('svc 0;','svc 0;','str.w r11,[r7]; dsb; isb;')))
        out.append(case(f'{"".join(p)}|11|{i}',1,1,hb=('push {r2,lr}; ' if pop else '')+body,ret='pop {r2,pc};' if pop else 'bx lr;',**a,**place(*p)))
    return out
def reg(r,v): return f'movw {r},#{v&0xffff}; movt {r},#{v>>16};'
if __name__=='__main__': main(f'k10_{SEED}',cases)
