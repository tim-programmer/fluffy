# SPDX-License-Identifier: Apache-2.0
"""What the cache scripts k1.py, k2.py... share: turning the data cache on and off around a sequence, timing one thing at
a time, and running them all on the board, which writes only its RAM."""
import os,pickle,re,shutil,sys
os.environ.pop('LABAXI',None)
import fastrun as f
P=24                                  # Results of each sequence. Those not used are zero.
A,B=0x2401c000,0x24020000             # Free AXI SRAM: 16 KB, and the block after the first 128 KB.
STEP=0x2000                           # Lines this far apart share a set of the 32 KB data cache.
with open(f.BOARD) as x: b=x.read()
f.BOARD=f.OUT+'/board_k.toml'
with open(f.BOARD,'w') as x: x.write(b.replace('size = 0x20000','size = 0x50000',1))   # AXI SRAM to 0x24050000.

SYNC='dsb\nisb\n'
KEEP='str r4,[r8],#4\n'
def read(a): return f'ldr r4,={a:#x}\nldr r4,[r4]\n'+KEEP
def write(a,v): return f'ldr r4,={a:#x}\nldr r5,={v:#x}\nstr r5,[r4]\n'+SYNC
def change(a,on=0,off=0): return f'ldr r4,={a:#x}\nldr r5,[r4]\nldr r7,={on:#x}\norr r5,r5,r7\nldr r7,={off:#x}\nbic r5,r5,r7\nstr r5,[r4]\n'+SYNC
def lines(op):                        # Every set and way.
    return f'ldr r4,={op:#x}\nldr r5,=0x1fe0\n91: movs r7,#0\n92: orr r3,r5,r7,lsl #30\nstr r3,[r4]\nadds r7,#1\ncmp r7,#4\nbne 92b\nsubs r5,#32\nbpl 91b\n'+SYNC
CCR,DC,IC=0xE000ED14,1<<16,1<<17
ON=lines(0xE000EF60)+change(CCR,DC)
OFF=change(CCR,0,DC)+lines(0xE000EF74)
def at(a): return f'ldr r6,={a:#x}\n'
def time(op): return SYNC+'ldr r1,[r0]\n'+op+'\nldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\n'

def far(body):                        # Constants without a literal pool, which long sequences would be too far from.
    return re.sub(r'ldr (r\d+),=(\w+)',lambda m:f'movw {m[1]},#{int(m[2],0)&0xffff}\nmovt {m[1]},#{int(m[2],0)>>16}',body)
def case(parts,on):
    body=''.join(parts); n=body.count('[r8],#4'); assert n<P
    ops='ldr r12,=0xE000EF00\n'
    # The last result is the time of the whole, which the lab takes from r1.
    return far((ON if on else '')+ops+body+f'movs r4,#0\n.rept {P-n}\n'+KEEP+'.endr\n'+(OFF if on else '')+'ldr r1,[r0]\n')
def go(C,name,limit=50000):
    """Fluffy's results, and those of three runs of the board: measured with `board`, not there with `dry`, or as saved."""
    out=f'{f.OUT}/{name}.pkl'; W=f'{f.OUT}/w_{name}'; cs=f.chunks(C,P,limit)
    with f.TP(6) as x:
        ds=list(x.map(lambda t:f.build(t[0],t[1],W),enumerate(cs)))
        fl=f.parse(cs,list(x.map(lambda d:f.fluffy(d,f.FL),ds)),P)
    print(len(C),'sequences in',len(cs),'images'); runs=[]
    if 'board' in sys.argv:
        runs=[f.parse(cs,[f.board(d) for d in ds],P) for _ in range(int(os.environ.get('RUNS','3')))]
        with open(out,'wb') as x: pickle.dump(runs,x)
    elif 'dry' not in sys.argv:
        if not os.path.exists(out): raise SystemExit(f'{out} is not there: use `board` to measure, or `dry` to run Fluffy only')
        with open(out,'rb') as x: runs=pickle.load(x)
    shutil.rmtree(W)
    if runs: print('runs that differ:',[k for k in runs[0] if any(r[k]!=runs[0][k] for r in runs)] or 'none')
    return fl,runs
