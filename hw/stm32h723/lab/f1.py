# SPDX-License-Identifier: Apache-2.0
"""Code and data in the STM32H723's flash. `f1.py image` builds what sector 7 (0x080E0000) must hold, k3.py's blocks of
code and 8 KB of data, and says how to write it. `f1.py regs` reads the clock and flash registers. `f1.py board` measures
each block three times from flash for each FLASH_ACR in ACRS (hexadecimal, default: as the bootloader left it), and loads
of flash from ITCM. `f1.py compare` runs Fluffy and compares it with what was saved, and SHOW=32,37 lists what differs."""
import subprocess
from k3 import *
BASE=0x080E0000; IMG=f.OUT+'/flash7'; ACR=0x52002000
CODE={k:(b if isinstance(b,tuple) else ('',b)) for k,b in BLOCKS.items()}
def tool(*a): subprocess.run(['arm-none-eabi-'+a[0],*a[1:]],check=True)
def image():
    s='.syntax unified\n.cpu cortex-m7\n.fpu fpv5-d16\n.thumb\n.text\n'
    for i,(_,b) in enumerate(CODE.values()): s+=f'.balign 32\n.global f{i}\nf{i}: dsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\nbx lr\n.balign 32\n.space 64\n'
    s+='.balign 8192\n.global data\ndata:\n.set n,0\n.rept 2048\n.word 0x5a000000+n\n.set n,n+1\n.endr\n'
    with open(IMG+'.S','w') as x: x.write(s)
    tool('gcc','-c','-mcpu=cortex-m7','-mthumb',IMG+'.S','-o',IMG+'.o'); tool('ld',f'-Ttext={BASE:#x}','-e',hex(BASE),IMG+'.o','-o',IMG+'.elf'); tool('objcopy','-O','binary',IMG+'.elf',IMG+'.bin')
def symbols(): return {l.split()[2]:int(l.split()[0],16) for l in subprocess.run(['arm-none-eabi-nm',IMG+'.elf'],capture_output=True,text=True,check=True).stdout.splitlines()}
def wrap(body,n,i=0,d=0,acr=None):
    return far('push {r7,r9,r10,r11,r12,lr}\n'+(read(ACR)+write(ACR,acr) if acr is not None else 'movs r4,#0\n'+KEEP)+read(ACR)+(ON if d else '')+(ION if i else '')+'movs r5,#3\nldr r2,=0x7fffffff\n'+body
      +f'movs r4,#0\n.rept {P-n-2}\n'+KEEP+'.endr\n'+(IOFF if i else '')+(OFF if d else '')
      # The first result is what the register was before.
      +(f'ldr r4,=0x52002000\nldr r5,[r8,#-{4*P}]\nstr r5,[r4]\n'+SYNC if acr is not None else '')+'pop {r7,r9,r10,r11,r12,lr}\nldr r0,=0xe0001004\nldr r1,[r0]\n')
LOADS={}
for n in (1,2,3,4,8,16): LOADS[f'{n} loads, a line each']=''.join(f'ldr.w r3,[r6,#{32*i}]\n' for i in range(n))
for n in (2,4,8,16,32): LOADS[f'{n} loads, a word each']=''.join(f'ldr.w r3,[r6,#{4*i}]\n' for i in range(n))
for n in (4,8): LOADS[f'{n} loads, a doubleword each']=''.join(f'ldr.w r3,[r6,#{8*i}]\n' for i in range(n))
for n in (2,4,8): LOADS[f'{n} loads of one word']='ldr.w r3,[r6]\n'*n
for n in (4,8,16,32): LOADS[f'2 loads, a line each, {n} NOP.W between']='ldr.w r3,[r6]\n'+'nop.w\n'*n+'ldr.w r3,[r6,#32]\n'
def cases(acrs):
    y=symbols(); C=[]
    for a in acrs:
        t='' if a is None else f'{a:02x}'
        for i,d in ((0,0),(1,0),(1,1)):
            for j,(k,(pre,_)) in enumerate(CODE.items()):
                C.append((f'code|{t}|{i}{d}|{k}',wrap(pre+f'mov.w r12,#3\n80: ldr r4,={y[f"f{j}"]|1:#x}\nblx r4\nsubs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n',3,i,d,a),900))
        for d in (0,1):
            for k,b in LOADS.items():
                C.append((f'data|{t}|0{d}|{k}',wrap(f'ldr r6,={y["data"]:#x}\nmov.w r12,#3\n.balign 32\n80:\ndsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n',3,0,d,a),1000))
    return C
REGS={'RCC_CR':0x58024400,'RCC_CFGR':0x58024410,'RCC_D1CFGR':0x58024418,'RCC_PLLCKSELR':0x58024428,'RCC_PLLCFGR':0x5802442c,'RCC_PLL1DIVR':0x58024430,'PWR_D3CR':0x58024818,'FLASH_ACR':ACR}
def measure(C,name):
    W=f'{f.OUT}/w_{name}'; cs=f.chunks(C,P,45000)
    with f.TP(6) as x: ds=list(x.map(lambda t:f.build(t[0],t[1],W),enumerate(cs)))
    runs=[f.parse(cs,[f.board(d) for d in ds],P) for _ in range(int(os.environ.get('RUNS','2')))]; shutil.rmtree(W)
    print(len(C),'sequences,',len(cs),'images; runs that differ:',[k for k in runs[0] if any(r[k]!=runs[0][k] for r in runs)] or 'none'); return runs
def fluffy(C,name,acr,img=IMG):
    """Fluffy's results, with the flash image and the wait states of `acr`."""
    W=f'{f.OUT}/w_{name}_{acr:02x}'; cs=f.chunks(C,P,45000); os.makedirs(W,exist_ok=True); board=W+'/board.toml'
    with open(f.BOARD) as x: t=x.read()
    t=t.replace('data-cache = 0x8000\n',f'data-cache = 0x8000\nflash-wait-states = {acr&15}\n',1)
    t+='\n[[memory]]\nname = "flash"\nbase = 0x08000000\nsize = 0x100000\n\n[[memory]]\nname = "FLASH_ACR"\nbase = 0x52002000\nsize = 0x100\n'
    with open(board,'w') as x: x.write(t)
    def one(d):
        for _ in range(3):
            p=f.port(); q=subprocess.Popen([f.FL,'run','--board',board,'--gdb',str(p),'--max-cycles','30000000',d+'/lab.elf'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            try:
                f.time.sleep(.25); subprocess.run(['arm-none-eabi-gdb','-nx','-batch',d+'/lab.elf','-ex',f'target remote localhost:{p}','-ex',f'restore {img}.bin binary {BASE:#x}','-ex',f'set {{int}}{ACR:#x}={acr:#x}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {d}/r.bin 0x24018000 0x2401c000'],capture_output=True,timeout=60)
            finally: q.kill(); q.wait()
            if os.path.exists(d+'/r.bin'):
                with open(d+'/r.bin','rb') as x: return x.read()
        raise SystemExit('no result from Fluffy '+d)
    with f.TP(6) as x:
        ds=list(x.map(lambda t:f.build(t[0],t[1],W),enumerate(cs))); out=f.parse(cs,list(x.map(one,ds)),P)
    shutil.rmtree(W); return out
def scores(b,fl):
    """By where from and which caches: first runs, and later ones."""
    for g in dict.fromkeys(tuple(k.split('|')[:3]) for k in fl):
        o=[]
        for w,i in (('first',(2,)),('later',(3,4))):
            d=[(fl[k][j]-b[k][j],b[k][j]) for k in fl if tuple(k.split('|')[:3])==g for j in i]; t=sum(x[1] for x in d)
            o.append(f'{w} exact {sum(x[0]==0 for x in d):3} within 2 {sum(abs(x[0])<3 for x in d):3} of {len(d):3}, total {sum(x[0] for x in d)/t:+7.2%}, error {sum(abs(x[0]) for x in d)/t:6.2%}')
        print(*g,' | '.join(o))
if __name__=='__main__':
    if 'image' in sys.argv:
        image(); print(os.path.getsize(IMG+'.bin'),f'bytes. Write it with: dfu-util -d 0483:df11 -a 0 -s {BASE:#x} -D {IMG}.bin')
    elif 'regs' in sys.argv:
        r=measure([('regs',far(''.join(read(a) for a in REGS.values())+f'movs r4,#0\n.rept {P-len(REGS)}\n'+KEEP+'.endr\n'),900)],'f1_regs')[0]['regs']
        for n,v in zip(REGS,r): print(f'{n:14} {v:08x}')
    elif 'board' in sys.argv and 'axi' not in sys.argv:
        runs=measure(cases([int(a,16) for a in os.environ['ACRS'].split(',')] if 'ACRS' in os.environ else [None]),'f1')
        with open(f.OUT+'/f1.pkl','wb') as x: pickle.dump(runs,x)
        for k,v in runs[0].items(): print(f'{k:60} acr {v[1]:02x}  '+' '.join(f'{x:5}' for x in v[2:5]))
    elif 'axi' in sys.argv:            # The same loads from AXI SRAM. `axi board` measures them.
        C=[(f'data|axi|0{d}|{k}',wrap(f'ldr r6,={B:#x}\nmov.w r12,#3\n.balign 32\n80:\ndsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n',3,0,d),1000) for d in (0,1) for k,b in LOADS.items()]
        fl=fluffy(C,'f1axi',0x37); b=measure(C,'f1axi')[0] if 'board' in sys.argv else fl
        for k in fl: print(f'{k:60} {" ".join(f"{x:4}" for x in b[k][2:5])}   Fluffy {" ".join(f"{x:4}" for x in fl[k][2:5])}')
    elif 'compare' in sys.argv:
        with open(f.OUT+'/f1.pkl','rb') as x: b=pickle.load(x)[0]
        fl={}
        for a in (0x32,0x33,0x34,0x37): fl.update(fluffy(cases([a]),'f1',a))
        scores(b,fl)
        for k in fl:
            if b[k][3:5]!=fl[k][3:5] and k.split('|')[1] in os.environ.get('SHOW','').split(','): print(f'{k:60} {" ".join(f"{x:4}" for x in b[k][2:5])}   Fluffy {" ".join(f"{x:4}" for x in fl[k][2:5])}')
    else: raise SystemExit(__doc__)
