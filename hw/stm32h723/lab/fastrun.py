# SPDX-License-Identifier: Apache-2.0
# fastrun.py: many images at once. build() them in parallel, fluffy() in parallel, board() one after another
import lab,os,struct,subprocess,time,shutil,socket,random
from concurrent.futures import ThreadPoolExecutor as TP
L=lab.L
ROOT=os.path.abspath(L+'/../../..'); OUT=ROOT+'/build/lab'+('/clock'+os.environ['CLOCK'] if os.environ.get('CLOCK') else ''); os.makedirs(OUT,exist_ok=True)
FL=os.environ.get('FLUFFY',ROOT+'/build/gcc/fluffy')
# The probes' board, with the vectors where the lab's image has them.
BOARD=OUT+'/board.toml'
with open(L+'/../board.toml') as x: _b=x.read().replace('vector-table = 0x24000000','vector-table = 0x24008000')
if os.environ.get('CLOCK'):
    # Its own results, and a Fluffy with the clock registers as memory. That does for CLOCK=1, which waits for no PLL.
    _b=_b.replace('data-cache = 0x8000\n','data-cache = 0x8000\n'+('' if os.environ['CLOCK']=='2' else 'bus-divider = 2\n'),1)+'\n[[memory]]\nname = "RCC"\nbase = 0x58024400\nsize = 0x100\n'
with open(BOARD,'w') as x: x.write(_b)
AX=lambda: bool(os.environ.get('LABAXI'))
def chunks(C,P,lim=50000):
    out=[];cur=[];size=0
    for s in C:
        if cur and (size+s[2]>lim or (len(cur)+1)*(P+1)>4000): out.append(cur);cur=[];size=0
        cur.append(s);size+=s[2]
    return out+[cur]
def build(i,c,W):
    d=f'{W}/{i}'; os.makedirs(d,exist_ok=True); out=[]
    for j,(n,b,_) in enumerate(c): out.append(f'begin 0\n.thumb_func\nt{j}:\n nop\n b.w u{j}\n .balign 32\nu{j}:\n ldr r1,[r0]\n {b}\n ldr r3,[r0]\n subs r3,r3,r1\n str r3,[r8],#4\n bx lr\n .ltorg\n')
    out.append('.section .table,"a"\n'+''.join(f'.word t{j}, 0\n' for j in range(len(c)))); open(d+'/body.inc','w').write(''.join(out))
    subprocess.run(['arm-none-eabi-gcc','-mcpu=cortex-m7','-mthumb','-mfloat-abi=hard','-mfpu=fpv5-d16','-nostdlib','-Wa,--no-warn','-Wa,--defsym,REPS=1',*([f'-Wa,--defsym,CLOCK={os.environ["CLOCK"]}'] if os.environ.get('CLOCK') else []),'-I'+d,'-T',L+('/lab_axi.ld' if AX() else '/lab.ld'),L+'/lab.S','-o',d+'/lab.elf'],check=True,cwd=d)
    subprocess.run(['arm-none-eabi-objcopy','-O','binary',d+'/lab.elf',d+'/lab.bin'],check=True); return d
def port():
    s=socket.socket(); s.bind(('127.0.0.1',0)); p=s.getsockname()[1]; s.close(); return p
def fluffy(d,fl):
    r=f'{d}/f{random.random()}.bin'
    for _ in range(3):
        p=port(); q=subprocess.Popen([fl,'run','--board',BOARD,'--gdb',str(p),'--max-cycles','30000000',d+'/lab.elf'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        try:
            time.sleep(.25); subprocess.run(['arm-none-eabi-gdb','-nx','-batch',d+'/lab.elf','-ex',f'target remote localhost:{p}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {r} 0x24018000 0x2401c000'],capture_output=True,timeout=60)
        finally: q.kill(); q.wait()
        if os.path.exists(r): x=open(r,'rb').read(); os.remove(r); return x
    raise SystemExit('no result from Fluffy '+d)
def board(d):
    u=[L+'/dfu',lab.serial()]; subprocess.run(u+['batch',d+'/lab.bin'],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    for _ in range(200):
        time.sleep(.05); r=subprocess.run(u+['results',d+'/res.bin'],capture_output=True,text=True)
        if r.returncode==0: return open(d+'/res.bin','rb').read()
        if r.returncode!=2: raise SystemExit(r.stderr)
    raise SystemExit('board did not return')
def parse(cs,ds,P):
    out={}
    for c,d in zip(cs,ds):
        w=struct.unpack('<4096I',d); assert w[0]==0x4d37524d and not w[1]&0x30000,hex(w[1])
        for i,s in enumerate(c): out[s[0]]=w[4+i*(P+1):4+i*(P+1)+P]
    return out
def both(C,P,fls,name,hw=True,saved=None):
    W=f'{OUT}/w_{name}'+('_a' if AX() else ''); cs=chunks(C,P); t0=time.time()
    with TP(10) as x:
        ds=list(x.map(lambda t:build(t[0],t[1],W),enumerate(cs)))
        fs=[parse(cs,list(x.map(lambda d:fluffy(d,fl),ds)),P) for fl in fls]
    t1=time.time(); bad=[k for k,v in fs[0].items() if not all(0<y<4000 for y in v)]; assert not bad,bad[:5]
    a=saved if saved is not None else parse(cs,[board(d) for d in ds],P) if hw else fs[0]
    shutil.rmtree(W); print(f'{len(cs)} images, {t1-t0:.0f} s host, {time.time()-t1:.0f} s board'); return a,fs
def measure(C,P,name):
    """The board's results and Fluffy's. The board runs only with `board`, after Fluffy has run the same, and
    replaces what was saved; otherwise the saved results are compared, or with `dry` only Fluffy runs."""
    import pickle,sys
    assert len({c[0] for c in C})==len(C)
    p=f"{OUT}/{name}{'_a' if AX() else ''}.pkl"; hw='board' in sys.argv; saved=None
    if not hw and 'dry' not in sys.argv:
        if not os.path.exists(p): raise SystemExit(f'{p} is not there: use `board` to measure, or `dry` to run Fluffy only')
        with open(p,'rb') as x: saved=pickle.load(x)
    a,f=both(C,P,[FL],name,hw,saved)
    if hw:
        with open(p,'wb') as x: pickle.dump(a,x)
    return a,f[0]
