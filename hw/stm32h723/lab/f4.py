# SPDX-License-Identifier: Apache-2.0
"""Exceptions with parts in flash: letters are where the vectors, the handler, the code and the stack are, T for tightly
coupled memory, A for AXI SRAM and F for flash. `f4.py image` makes sector 7's contents, `f4.py dry` runs Fluffy,
`f4.py board` measures and `f4.py compare` compares, with SHOW for the groups to list, SHIFT for NOPs
before the SVC (another image), ACRS and KINDS for what to run. Each runs five times, with the
cycles to the handler's first instruction and from its last to the code after."""
import ex
import f1
from f1 import *
from k8 import BASIC,caches
SHIFT=int(os.environ.get('SHIFT','0')); TAG='f4' if not SHIFT else f'f4_{SHIFT}'
IMG=f.OUT+'/flash7_'+TAG; ACRS=tuple(int(a,16) for a in os.environ.get('ACRS','32,37').split(','))
H='ldr.w r4,[r0]\nnop\nnop\nnop\nnop\nldr.w r5,[r0]\nbx lr\n'
HC='ldr.w r4,[r0]\nstr.w r11,[r7]\ndsb\nldr.w r5,[r0]\nbx lr\n'
HANDLERS={'svc':('',H),'chain':('',HC),'+24':('nop.w\n'*6,H)}
J='bx lr\n'
def handler(k): return HANDLERS[k][0]+'99:\n'+HANDLERS[k][1]
def at(k): return 24 if k=='+24' else 0
def run(): return 'dsb\n'+'nop\n'*14+'isb\n'+'nop\n'*SHIFT+'ldr.w r1,[r0]\nsvc 0\nldr.w r12,[r0]\ndsb\nsub.w r4,r4,r1\nsub.w r12,r12,r5\n'
def image():
    s='.syntax unified\n.cpu cortex-m7\n.fpu fpv5-d16\n.thumb\n.text\n'
    for h in 'TAF':
        for k in HANDLERS:
            a=f'h_{list(HANDLERS).index(k)}+{at(k)}+1' if h=='F' else hex(ex.HA['itcm' if h=='T' else 'axi']+at(k)+1)
            j='late+1' if h=='F' else hex(ex.HA['itcm' if h=='T' else 'axi']+0x100+1)
            s+=f'.balign 1024\n.global v_{h}{list(HANDLERS).index(k)}\nv_{h}{list(HANDLERS).index(k)}:\n.word 0x20010000'+',fault+1'*10+f',{a},fault+1,fault+1,{j},fault+1\n'
    for n,k in enumerate(HANDLERS): s+=f'.balign 1024\n.global h_{n}\nh_{n}:\n{handler(k)}'
    s+=f'.balign 1024\n.global late\nlate: {J}.balign 32\nfault: ldr r3,=0x2400800c\nldr r3,[r3]\nbx r3\n.ltorg\n.balign 1024\n.global code\ncode: {run()}bx lr\n.balign 32\n.space 64\n'
    with open(IMG+'.S','w') as x: x.write(s)
    tool('gcc','-c','-mcpu=cortex-m7','-mthumb',IMG+'.S','-o',IMG+'.o'); tool('ld',f'-Ttext={BASE:#x}','-e',hex(BASE),IMG+'.o','-o',IMG+'.elf'); tool('objcopy','-O','binary',IMG+'.elf',IMG+'.bin')
KINDS={'svc':('svc',1),'room for fp':('svc',0),'chain':('chain',1),'+24':('+24',1)}
if 'KINDS' in os.environ: KINDS={k:KINDS[k] for k in os.environ['KINDS'].split(',')}
N=[0]
def case(v,h,s,i,d,name,acr,y,code):
    N[0]+=1; u=f'z{N[0]}'; k,basic=KINDS[name]; on,off=caches(i,d); n=list(HANDLERS).index(k)
    place=ex.HA['axi' if h=='A' else 'itcm']; vt=ex.PL['axi' if v=='A' else 'dtcm']
    target=y[f'h_{n}']+at(k)+1 if h=='F' else place+at(k)+1; late=y['late']+1 if h=='F' else place+0x101
    b=f'''push {{r0-r7,r9-r11,lr}}
ldr r7,={vt}
ldr r3,=0x24008000
movs r2,#16
80: ldr r5,[r3],#4
str r5,[r7],#4
subs r2,#1
bne 80b
subs r7,#64
ldr r3,={target:#x}
str r3,[r7,#44]
ldr r3,={late:#x}
str r3,[r7,#56]
ldr r3,=.LH{u}
ldr r5,={place}
movs r2,#64
81: ldr r1,[r3],#4
str r1,[r5],#4
subs r2,#1
bne 81b
ldr r3,=.LJ{u}
ldr r1,[r3]
ldr r5,={place+0x100}
str r1,[r5]
ldr r3,=0xe000ed08
ldr r7,={(y[f"v_{h}{n}"] if v=="F" else vt):#x}
str r7,[r3]
mov r10,sp
ldr r3,={ex.SP['axi' if s=='A' else 'dtcm']}
mov sp,r3
dsb
isb
{on}{BASIC if basic else ''}ldr r7,=0xe000ed04
ldr r11,=0x10000000
mov.w r6,#5
b.w .Lc{u}
.ltorg
.balign 32
.LH{u}:
{handler(k)}.balign 32
.LJ{u}: {J}nop
.balign 32
.Lc{u}:
'''+(f'ldr.w r3,={y["code"]+1:#x}\nblx r3\n' if code=='F' else run())+f'''str.w r4,[r8],#4
str.w r12,[r8],#4
dsb
subs r6,#1
bne.w .Lc{u}
{off}mov sp,r10
ldr r7,=0x24008000
ldr r3,=0xe000ed08
str r7,[r3]
dsb
isb
pop {{r0-r7,r9-r11,lr}}
b.w .Le{u}
.ltorg
.Le{u}:
'''
    return (f'{i}{d}|{acr:02x}|{name}|{v}{h}{code}{s}',wrap(b,10,0,0,acr),1100)
def cases(acr,far_code):
    """`far_code` is for images whose own code is in AXI SRAM."""
    y=symbols(); r='A' if far_code else 'T'; C=[]
    for v in 'TAF':
        for h in 'TAF':
            for code in (r,'F') if not far_code else (r,):
                if 'F' not in v+h+code: continue
                for s in 'TA':
                    for i,d in ((0,0),(1,0),(0,1),(1,1)):
                        for name in KINDS: C.append(case(v,h,s,i,d,name,acr,y,code))
    return C
def table(b,fl):
    show=os.environ.get('SHOW','').split(','); T={}
    for k in fl:
        e=[(fl[k][2+j]-b[k][2+j],j) for j in range(10)]; g='|'.join(k.split('|')[:3])
        for w,js in (('first entry',(0,)),('first return',(1,)),('entry',(4,6,8)),('return',(5,7,9))):
            t=T.setdefault((g,w),[]); t+=[e[j][0] for j in js]
        if g in show: print(k,'board',b[k][2:4],b[k][6:8],'Fluffy',fl[k][2:4],fl[k][6:8])
    for g in dict.fromkeys(k[0] for k in T): print(f'{g:22}',' '.join(f'{w}: exact {sum(x==0 for x in t)}/{len(t)} {min(t):+}..{max(t):+};' for (q,w),t in T.items() if q==g))
if __name__=='__main__':
    f1.IMG=IMG
    if 'image' in sys.argv: image(); print(os.path.getsize(IMG+'.bin'),'bytes'); raise SystemExit
    b={}; fl={}
    for far_code in (0,1):
        if far_code: os.environ['LABAXI']='1'
        else: os.environ.pop('LABAXI',None)
        for a in ACRS:
            C=cases(a,far_code)
            if 'board' in sys.argv: b.update(measure(C,f'f4_{far_code}')[0])
            fl.update(fluffy(C,'f4',a,IMG))
    if 'board' in sys.argv:
        with open(f.OUT+f'/{TAG}.pkl','wb') as x: pickle.dump(b,x)
    if 'dry' in sys.argv: print(len(fl),'ran', list(fl.items())[:2])
    else:
        with open(f.OUT+f'/{TAG}.pkl','rb') as x: b=pickle.load(x)
        table(b,fl)
