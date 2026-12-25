# SPDX-License-Identifier: Apache-2.0
# held out: random short loops from the first time they run, one or two after each other or one in the other. Measured after the rules were chosen (seed 555001 before the last change)
import b1,fastrun,random,sys
from b1 import P
R=random.Random(555002)
def fill(n): return ';'.join(R.choice(('nop','nop','adds r2,#1','adds r4,#1','eors r2,r4','add.w r5,r5,#1','ldr r4,[r6]','ands r5,r2')) for _ in range(n))+';' if n else ''
def loop(l,r,inner=''): return f'movs {r},#{R.choice((1,2,3,4,5,6,8,12,16))};'+fill(R.randint(0,3))+f'{l}:'+fill(R.choice((0,0,1,1,2,3,4,6)))+inner+f'subs {r},#1;'+R.choice(('','','','nop;','nop;nop;','nop;nop;nop;nop;'))+R.choice(('bne.n','bne.n','bne.w'))+f' {l};'+fill(R.randint(0,3))
def body():
    # r1 is the start time: r3 counts the outer loop
    k=R.randrange(3)
    if k==0: return loop('5','r7')
    if k==1: return loop('5','r7')+loop('6','r7')
    return loop('5','r3',loop('6','r7'))
def back(b): 
    for l in '56': b=b.replace(f'bne.n {l};',f'bne.n {l}b;').replace(f'bne.w {l};',f'bne.w {l}b;')
    return b
C=[b1.wrap(i,'nop;'*R.randint(0,3)+back(body()),260) for i in range(400)]
if __name__=='__main__':
    a,f=fastrun.measure(C,P,'holdb')
    for r in range(P): print('run',r+1,'exact',sum(a[c][r]==f[c][r] for c in a),'of',len(a),'error',sum(abs(a[c][r]-f[c][r]) for c in a))
