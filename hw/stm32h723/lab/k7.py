# SPDX-License-Identifier: Apache-2.0
"""Random sequences to judge the cache rules by, with code and data in AXI SRAM and both caches on. Used as k1.py. Each
runs three times: the first finds nothing in the caches. Change SEED once it has been used to find a rule."""
import random
import k3
from kc import *
SEED=int(os.environ.get('SEED','880001'))
R=random.Random(SEED); REG=('r2','r3','r4','r7','r9','r10','r11')
def sequence():
    o=[]; n=R.randint(12,60); near=R.random()<.6; k=0
    kinds=R.choice((('alu',5),('ld',3),('st',2)),) and [('alu',R.randint(2,8)),('mul',R.randint(0,2)),('ld',R.randint(0,5)),('st',R.randint(0,4)),('many',R.randint(0,1)),('br',R.randint(0,2)),('nop',R.randint(0,3))]
    pool=[x for x,w in kinds for _ in range(w)]
    def off(size): return size*R.randrange((256 if near else 2048)//size)
    while len(o)<n:
        x=R.choice(pool); d,a,b=(R.choice(REG) for _ in range(3))
        if x=='alu': o.append(R.choice((f'add.w {d},{a},#1',f'eor.w {d},{a},{b}',f'adds {R.choice(REG[:4])},#1',f'add.w {d},{a},{b},lsl #2')))
        elif x=='mul': o.append(R.choice((f'mul {d},{a},{b}',f'mla {d},{a},{b},{d}')))
        elif x=='nop': o.append('nop')
        elif x in ('ld','st'):
            s,z=R.choice((('',4),('',4),('',4),('h',2),('b',1))); o.append(f'{"ldr" if x=="ld" else "str"}{s}.w {d},[r6,#{off(z)}]')
        elif x=='many':
            m=sorted(R.sample(REG,R.randint(2,7)),key=REG.index); o+=[f'add.w lr,r6,#{off(4)}',f'{R.choice(("ldm","stm"))}.w lr,{{{",".join(m)}}}']
        else:
            k+=1; q=R.random(); t=k%10
            if q<.5: o+=[f'cmp.w r5,#{R.choice((0,3))}',f'bne.n 7{t}f']+['nop']*R.randint(0,6)+[f'7{t}:']
            else: o+=[f'b.n 7{t}f']+['nop']*R.randint(0,10)+[f'7{t}:']
    return ('push {r9,r10,r11,lr}\n'+f'ldr r6,={B:#x}\n'+SYNC,'\n'.join(o)+'\n')
def seq(block):
    """As k3.seq() with both caches on, but the sequence may use r3."""
    s=k3.seq(block,1,1); return s.replace('b\nldr r3,[r0]\n','b\nldr r3,[r0]\n').replace("movs r4,#0\n.rept","pop {r9,r10,r11,lr}\nmovs r4,#0\n.rept")
N=int(os.environ.get('COUNT','240')); C=[]
for i in range(N):
    b=sequence(); C.append((i,seq(b),k3.size(b)+500))
if __name__=='__main__':
    os.environ['LABAXI']='1'; fl,runs=go(C,f'k7_{SEED}',36000)
    if runs:
        for what,p in (('cold',(0,)),('warm',(1,2))):
            for u,v in ((what,fl),)+((('board run 2',runs[1]),) if len(runs)>1 else ()):
                d=[(v[c[0]][i]-runs[0][c[0]][i],runs[0][c[0]][i],c[0]) for c in C for i in p]; t=sum(x[1] for x in d)
                print(f'{u:12} exact {sum(x[0]==0 for x in d)}, within 2 {sum(abs(x[0])<3 for x in d)} of {len(d)}; total {sum(x[0] for x in d)/t:+.2%}, error {sum(abs(x[0]) for x in d)/t:.2%} of {t}; worst',*(f'{x[2]}:{x[0]:+}/{x[1]}' for x in sorted(d,key=lambda x:-abs(x[0]))[:6]))
        if 'show' in sys.argv:
            for i in map(int,sys.argv[sys.argv.index('show')+1:]): print(i,runs[0][i][:3],fl[i][:3],sep=' '); print(C[i][1].split('80:\n')[1].split('subs.w r12')[0].replace('\n','; '))
