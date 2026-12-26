# SPDX-License-Identifier: Apache-2.0
"""Transfers of several registers that hit in the data cache, with code in ITCM. Used as k1.py."""
from kc import *
from k4 import WARM,D,st,ld
R=('r2','r4','r5','r7','r9','r10','r11','lr')      # r3 has the counter's value after each.
rs=lambda n: '{'+','.join(R[:n])+'}'
T={}
def row(name,items): T[name]=(['push {r9,r10,r11,lr}\n'+WARM]+[time(x) for x in items]+['pop {r9,r10,r11,lr}\n'],len(items),1)
N=range(0,14); K=range(2,9)
def moved(o): return 'mov r12,r6\n' if o==0 else f'add r12,r6,#{o}\n'
for o in (0,4,8,24): row(f'LDM of 2 to 8, from {o}',[moved(o)+f'ldm.w r12,{rs(n)}\n' for n in K])
for o in (0,4,8,24): row(f'STM of 2 to 8, to {o}',[moved(o)+f'stm.w r12,{rs(n)}\n' for n in K])
for n in (4,8):
    row(f'STM of {n}, +n, load 256',[f'stm.w r6,{rs(n)}\n'+D*k+ld(256,r=4) for k in N])
    row(f'STM of {n}, +n, load of the first',[f'stm.w r6,{rs(n)}\n'+D*k+ld(0,r=4) for k in N])
    row(f'STM of {n}, +n, load of the last',[f'stm.w r6,{rs(n)}\n'+D*k+ld(4*n-4,r=4) for k in N])
    row(f'STM of {n}, +n, LDM of the same',[f'stm.w r6,{rs(n)}\n'+D*k+f'ldm.w r6,{rs(n)}\n' for k in N])
    row(f'STM of {n}, +n, LDM from 256',[f'add r12,r6,#256\nstm.w r6,{rs(n)}\n'+D*k+f'ldm.w r12,{rs(n)}\n' for k in N])
    row(f'STM of {n}, +n, STM to 256',[f'add r12,r6,#256\nstm.w r6,{rs(n)}\n'+D*k+f'stm.w r12,{rs(n)}\n' for k in N])
row('2 stores 8 on, +n, STM of 8 to 256',['add r12,r6,#256\n'+st(0)+st(8)+D*k+f'stm.w r12,{rs(8)}\n' for k in N])
row('n loads, then STM of 8',[''.join(ld(256+8*i,r=5) for i in range(k))+f'stm.w r6,{rs(8)}\n' for k in N])
# A call that saves eight registers and gives them back, with its stack in the cache.
def call(work): return f'mov r12,sp\nadd r3,r6,#256\nmov sp,r3\nbl 71f\nb.w 72f\n.balign 8\n71: push.w {{r4,r5,r7,r9,r10,r11,r12,lr}}\n{work}pop.w {{r4,r5,r7,r9,r10,r11,r12,pc}}\n72: mov sp,r12\n'
row('a call that saves 8, with n ADDS inside, 6 times',[call(D*k) for k in N for _ in range(1)])
row('the same, with a load inside',[call(ld(0,r=5)+D*k) for k in N])
row('the same, POP to LR and BX',[call(D*k).replace('r12,pc}\n','r12,lr}\nbx lr\n') for k in N])
row('nested 3 deep',['mov r12,sp\nadd r3,r6,#256\nmov sp,r3\n'+f'push.w {rs(8)}\n'*3+D*k+f'pop.w {rs(8)}\n'*3+'mov sp,r12\n' for k in N])
C=[(k,case(p,on),9000) for k,(p,n,on) in T.items()]
if __name__=='__main__':
    fl,runs=go(C,'k6'); r=(runs or [fl])[0]; bad=0
    for k,(p,n,on) in T.items():
        d=[y-x for x,y in zip(r[k][:n],fl[k][:n])]; bad+=sum(x!=0 for x in d)
        print(f'{k:48}',*(f'{x:3}{f"({y:+})" if y else "":5}' for x,y in zip(r[k],d)))
    print(bad,'differ')
