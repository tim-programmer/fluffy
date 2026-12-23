# SPDX-License-Identifier: Apache-2.0
"""lab.run([(name, body, align=0, actlr=0, post='')], reps) -> {name:(cycles per repeat)}. Runs on the board (or Fluffy)."""
import subprocess, struct, time, os, hashlib, json
L=os.path.dirname(os.path.abspath(__file__)); 
SER=None
def serial():
    global SER
    if not SER:
        o=subprocess.run(['dfu-util','-l'],capture_output=True,text=True).stdout
        SER=o.split('serial="')[1].split('"')[0]
    return SER
def build(samples,reps):
    out=[]
    for i,s in enumerate(samples):
        name,body=s[0],s[1]; al=s[2] if len(s)>2 else 0
        post=s[4] if len(s)>4 else ''
        out.append(f'''begin {al}
.thumb_func
t{i}: 
    nop
    b.w u{i}
    .balign 32
    .rept {al}
    nop
    .endr
u{i}:
    ldr r1,[r0]
    {body}
    ldr r3,[r0]
    subs r3,r3,r1
    str r3,[r8],#4
    {post}
    bx lr
    .ltorg
''')
    out.append('.section .table,"a"\n')
    for i,s in enumerate(samples): out.append(f'.word t{i}, {s[3] if len(s)>3 else 0:#x}\n')
    open(L+'/body.inc','w').write(''.join(out))
    subprocess.run(['arm-none-eabi-gcc','-mcpu=cortex-m7','-mthumb','-mfloat-abi=hard','-mfpu=fpv5-d16','-nostdlib','-Wa,--no-warn',f'-Wa,--defsym,REPS={reps}','-I'+L,'-T',L+('/lab_axi.ld' if os.environ.get('LABAXI') else '/lab.ld'),L+'/lab.S','-o',L+'/lab.elf'],check=True,cwd=L)
    subprocess.run(['arm-none-eabi-objcopy','-O','binary',L+'/lab.elf',L+'/lab.bin'],check=True)
def board():
    d=[L+'/dfu',serial()]
    subprocess.run(d+['batch',L+'/lab.bin'],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    for _ in range(60):
        time.sleep(.2)
        r=subprocess.run(d+['results',L+'/res.bin'],capture_output=True,text=True)
        if r.returncode==0: return open(L+'/res.bin','rb').read()
        if r.returncode!=2: raise SystemExit(r.stderr)
    raise SystemExit('board did not return')
def run(samples,reps=3,cache=True):
    res={}
    cap=min(4090//reps,900)
    chunks=[]; cur=[];size=0
    for s in samples:
        n=100+4*(s[1].count(";")+s[1].count("\n")+1)+sum(int(x) for x in __import__("re").findall(r"\.space (\d+)",s[1]))
        if '.rept' in s[1]: n+=400
        if len(cur)>=cap or size+n>50000: chunks.append(cur);cur=[];size=0
        cur.append(s);size+=n
    if cur: chunks.append(cur)
    for c in chunks:
        key=hashlib.sha256(json.dumps([c,reps]+(['axi'] if os.environ.get('LABAXI') else [])).encode()).hexdigest()[:24]
        f=L+'/cache/'+key
        if cache and os.path.exists(f): d=open(f,'rb').read()
        else:
            build(c,reps); d=board()
            if cache: os.makedirs(L+'/cache',exist_ok=True); open(f,'wb').write(d)
        w=struct.unpack('<4096I',d)
        assert w[0]==0x4d37524d and not w[1]&0x30000,hex(w[1])
        for i,s in enumerate(c): res[s[0]]=w[4+i*reps:4+(i+1)*reps]
    return res
