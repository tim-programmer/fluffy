# SPDX-License-Identifier: Apache-2.0
from srt import timed
from lab import run
from flf import frun
W=(('n','nop;nop;'),('w','nop.w;nop.w;'))
L=lambda a:'ldr.w r1,[r4,#%d];ldr.w r2,[r4,#%d];'%a
pre={'stall':('',''),'br':('b.w 71f;.balign 8;71: ',''),'bl bx':('bl 72f;b.w 73f;.balign 8;72: bx lr;.balign 8;nop;nop;73: ',''),
 'ret':('bl 72f;',';b.w 73f;.balign 8;72: push {r4,lr};nop;nop;nop;nop;nop;nop;pop {r4,pc};73: ')}
S=[]
for p,(a,z) in pre.items():
    for w,f in W:
        for k in range(0,9):
            for m,ad in (('i','0x9000'),('d','0x20001000')):
                S.append((f'{p}|{w}|{k}|{m}',timed('a',f'ldr r4,={ad};nop',a+f*k+L((4,8))+'nop.w;nop.w;nop.w;nop.w'+z)))
if __name__=='__main__':
    c=run(S,4); f=frun(S,4)
    for p in pre:
        for w,_ in W:
            g=lambda r,m:[r[f'{p}|{w}|{k}|{m}'][2] for k in range(9)]
            print(f'{p:6}{w} i {g(c,"i")} d {g(c,"d")}  extra {[x-y for x,y in zip(g(c,"i"),g(c,"d"))]}\n     fluffy {g(f,"i")}   {g(f,"d")}        {[x-y for x,y in zip(g(f,"i"),g(f,"d"))]}')
