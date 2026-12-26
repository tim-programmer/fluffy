# SPDX-License-Identifier: Apache-2.0
"""Random sequences to judge the flash timing by, in flash and in ITCM, with loads from flash, literals, AXI SRAM and
DTCM and stores to the last two. As f1.py: `SEED=n f2.py image` makes sector 7's contents, `f2.py board` measures them
with 2, 4 and 7 wait states and each set of caches, and `f2.py compare` compares Fluffy with that. Each runs three
times. Use a seed once to judge a rule."""
import random
import f1
from f1 import *
SEED=int(os.environ.get('SEED','770001')); N=int(os.environ.get('COUNT','80'))
IMG=f.OUT+f'/flash7_{SEED}'; REG=('r2','r3','r4','r7','r9','r10','r11')
def sequence(R):
    o=[]; n=R.randint(10,60); near=R.random()<.6; k=0
    kinds=[('alu',R.randint(2,8)),('mul',R.randint(0,2)),('flash',R.randint(0,4)),('lit',R.randint(0,2)),('ld',R.randint(0,3)),('st',R.randint(0,3)),('many',R.randint(0,1)),('br',R.randint(0,2)),('nop',R.randint(0,3))]
    pool=[x for x,w in kinds for _ in range(w)]; ram=R.choice(('r5','r5','sp'))
    def off(size): return size*R.randrange((128 if near else 1024)//size)
    while len(o)<n:
        x=R.choice(pool); d,a,b=(R.choice(REG) for _ in range(3)); s,z=R.choice((('',4),('',4),('',4),('h',2),('b',1)))
        if x=='alu': o.append(R.choice((f'add.w {d},{a},#1',f'eor.w {d},{a},{b}',f'adds {R.choice(REG[:4])},#1',f'add.w {d},{a},{b},lsl #2')))
        elif x=='mul': o.append(R.choice((f'mul {d},{a},{b}',f'mla {d},{a},{b},{d}')))
        elif x=='nop': o.append('nop')
        elif x=='flash': o.append(f'ldr{s}.w {d},[r6,#{off(z)}]')
        elif x=='lit': o.append(f'ldr.w {d},={R.getrandbits(32)|0x10000001:#x}')
        elif x in ('ld','st'): o.append(f'{"ldr" if x=="ld" else "str"}{s}.w {d},[{ram},#{off(z)}]')
        elif x=='many':
            m=sorted(R.sample(REG,R.randint(2,7)),key=REG.index); st=R.random()<.4
            o+=[f'add.w lr,{ram if st else "r6"},#{off(4)}',f'{"stm" if st else "ldm"}.w lr,{{{",".join(m)}}}']
        else:
            k+=1; q=R.random(); t=k%10
            if q<.5: o+=[f'cmp.w r5,#0',f'{R.choice(("bne","beq"))}.n 7{t}f']+['nop']*R.randint(0,6)+[f'7{t}:']
            else: o+=[f'b.n 7{t}f']+['nop']*R.randint(0,10)+[f'7{t}:']
    return '\n'.join(o)+'\n'
def bodies(): R=random.Random(SEED); return [sequence(R) for _ in range(N)]
# The time is read as near as can be to what is measured. The stack pointer is lowered, as it is a base too.
def code(b): return f'dsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\n'
def image():
    s='.syntax unified\n.cpu cortex-m7\n.fpu fpv5-d16\n.thumb\n.text\n'
    for i,b in enumerate(bodies()): s+=f'.balign 32\n.global f{i}\nf{i}: push {{lr}}\nsub.w sp,sp,#1056\nnop.w\n{code(b)}add.w sp,sp,#1056\npop {{pc}}\n.ltorg\n.balign 32\n.space 64\n'
    s+='.balign 8192\n.global data\ndata:\n.set n,0\n.rept 2048\n.word 0x5a000000+n\n.set n,n+1\n.endr\n'
    with open(IMG+'.S','w') as x: x.write(s)
    tool('gcc','-c','-mcpu=cortex-m7','-mthumb',IMG+'.S','-o',IMG+'.o'); tool('ld',f'-Ttext={BASE:#x}','-e',hex(BASE),IMG+'.o','-o',IMG+'.elf'); tool('objcopy','-O','binary',IMG+'.elf',IMG+'.bin')
def cases(acr):
    f1.IMG=IMG; y=symbols(); C=[]; B_=bodies()
    pre=f'ldr r6,={y["data"]:#x}\nldr r5,={B:#x}\n'+'movs r2,#1\nmovs r3,#2\nmovs r4,#3\nmovs r7,#4\nmovs r9,#5\nmovs r10,#6\nmovs r11,#7\nmovw r12,#2000\n81: subs.w r12,r12,#1\nbne.w 81b\nmov.w r12,#3\n'
    end='subs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n'
    for i,d in ((0,0),(1,0),(1,1)):
        for j in range(N): C.append((f'flash|{acr:02x}|{i}{d}|{j}',wrap(pre+f'80: ldr r3,={y[f"f{j}"]|1:#x}\nblx r3\n'+end,3,i,d,acr),950))
    for d in (0,1):
        for j,b in enumerate(B_):
            # wrap() would make its literals into MOVW and MOVT, so they are put here as loads of flash.
            C.append((f'itcm|{acr:02x}|0{d}|{j}',wrap(pre+'sub.w sp,sp,#1056\n.balign 32\n80: nop.w\nnop.w\nnop.w\n'+code('\n'.join(l for l in b.split('\n') if '=' not in l))+end+'add.w sp,sp,#1056\n',3,0,d,acr),1200))
    return C
ACRS=(0x32,0x34,0x37)
if __name__=='__main__':
    f1.IMG=IMG; out=f'{f.OUT}/f2_{SEED}.pkl'
    if 'image' in sys.argv: image(); print(os.path.getsize(IMG+'.bin'),f'bytes. Write it with: dfu-util -d 0483:df11 -a 0 -s {BASE:#x} -D {IMG}.bin')
    elif 'dry' in sys.argv:
        for a in ACRS: print(f'{a:02x}',len(fluffy(cases(a),f'f2_{SEED}',a,IMG)),'ran')
    else:
        if 'board' in sys.argv:
            b=measure([c for a in ACRS for c in cases(a)],f'f2_{SEED}')[0]
            with open(out,'wb') as x: pickle.dump(b,x)
        with open(out,'rb') as x: b=pickle.load(x)
        fl={}
        for a in ACRS: fl.update(fluffy(cases(a),f'f2_{SEED}',a,IMG))
        scores(b,fl)
        for k in os.environ.get('SHOW','').split(','):
            if k: print(k,b[k][2:5],fl[k][2:5],bodies()[int(k.split('|')[3])].replace('\n','; '))
        if 'worst' in sys.argv:
            for g in dict.fromkeys(tuple(k.split('|')[:3]) for k in fl):
                w=sorted((k for k in fl if tuple(k.split('|')[:3])==g),key=lambda k:-abs(fl[k][4]-b[k][4]))[:6]; print(*g,' '.join(f'{k.split("|")[3]}:{fl[k][4]-b[k][4]:+}/{b[k][4]}' for k in w))
