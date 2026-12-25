# SPDX-License-Identifier: Apache-2.0
"""The caches: their registers, and what the first accesses to AXI SRAM cost with the data cache on.

    k1.py dry     Fluffy only: do this first
    k1.py board   measure, and save in build/lab
    k1.py         compare Fluffy with what was saved

The code runs from ITCM. Each sequence invalidates the data cache before it turns it on, and turns it off and
cleans it at its end, so the bootloader finds the caches as it left them. Only RAM is written."""
import os,pickle,shutil,sys
os.environ.pop('LABAXI',None)
import fastrun as f
P=24                                  # Results of each sequence. Those not used are zero.
A,B=0x2401c000,0x24020000             # Free AXI SRAM: 16 KB, and the block after the first 128 KB.
STEP=0x2000                           # Lines this far apart share a set of the 32 KB data cache.
OUT=f.OUT+'/k1.pkl'
with open(f.BOARD) as x: b=x.read()
f.BOARD=f.OUT+'/board_k1.toml'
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

REGISTERS=[('CCR',read(CCR)),('CLIDR',read(0xE000ED78)),('CTR',read(0xE000ED7C)),
  ('CSSELR at first',read(0xE000ED84)),
  ('CCSIDR, data',write(0xE000ED84,0)+read(0xE000ED80)),
  ('CSSELR, all ones',write(0xE000ED84,0xffffffff)+read(0xE000ED84)),
  ('CCSIDR, instructions',read(0xE000ED80)+write(0xE000ED84,0)),
  ('CACR',read(0xE000EF9C)),
  # r12 holds it, to put it back.
  ('CACR, all ones','ldr r4,=0xE000EF9C\nldr r12,[r4]\n'+write(0xE000EF9C,0xffffffff)+read(0xE000EF9C)),
  ('CACR, zero',write(0xE000EF9C,0)+read(0xE000EF9C)+'ldr r4,=0xE000EF9C\nstr r12,[r4]\n'+SYNC),
  ('CCR, both on',lines(0xE000EF60)+write(0xE000EF50,0)+change(CCR,DC|IC)+read(CCR)),
  ('CCR, both off',change(CCR,0,DC|IC)+lines(0xE000EF74)+write(0xE000EF50,0)+read(CCR)),
  ('ACTLR',read(0xE000E008)),('MPU_TYPE',read(0xE000ED90)),('MPU_CTRL',read(0xE000ED94)),
  ('ITCMCR',read(0xE000EF90)),('DTCMCR',read(0xE000EF94)),('AHBPCR',read(0xE000EF98)),
  ('AHBSCR',read(0xE000EFA0)),('ABFSR',read(0xE000EFA8)),
  ('ID_MMFR0',read(0xE000ED50)),('ID_MMFR1',read(0xE000ED54)),('ID_MMFR2',read(0xE000ED58)),('ID_MMFR3',read(0xE000ED5C))]
assert len(REGISTERS)==P

L,S='ldr.w r3,[r6{}]','str.w r3,[r6{}]'
off=lambda n: f',#{n}' if n else ''
load=lambda *o: '\n'.join(L.format(off(n)) for n in o)
store=lambda *o: '\n'.join(S.format(off(n)) for n in o)
WAYS=''.join(at(B+n*STEP)+load(0)+'\n' for n in range(6))
def ways(n): return ''.join(at(B+i*STEP)+time(load(0)) for i in n)
TIMED={
 # name: (what is timed one by one, with the cache as the ones before left it)
 'words of a line':[at(A)]+[time(load(n)) for n in (0,0,4,8,24,32,28)],
 'from the middle':[at(A+0x100)]+[time(load(n)) for n in (16,0,8,24,16)],
 'two at once':[at(A+0x200)]+[time(load(*n)) for n in ((0,4),(32,40),(64,96),(128,160,192),(0,4),(0,8),(0,32))],
 'miss, then ADDS':[at(A+0x400)]+[time(load(32*n)+'\n'+'adds r2,#1\n'*(4*n)) for n in range(8)],
 'use of a miss':[at(A+0x600)]+[time(load(32*n)+'\n'+'nop\n'*(4*n)+'adds r2,r3') for n in range(8)],
 'stores':[at(A+0x800)]+[time(x) for x in (store(0),store(0),load(0),load(64),store(64),store(64,68,72,76),store(96)+'\n'+load(96),store(128,160,192,224))],
 'line written whole':[at(A+0xa00)]+[time(store(*range(32*n,32*n+32,4))) for n in range(8)],
 'DSB after a store':[at(A+0xc00)]+[time(x+'\ndsb') for x in (store(0),store(0),load(32),store(32),'')],
 # Six lines in a set of four ways, and which of them are still there.
 'which stay, loads':[WAYS,SYNC,ways((5,4,3,2,1,0,5,4,3,2,1,0))],
 'which stay, used':[''.join(at(B+0x40+n*STEP)+load(0)+'\n'+at(B+0x40)+load(0)+'\n' for n in range(6)),SYNC]+[at(B+0x40+i*STEP)+time(load(0)) for i in range(6)],
 'push out clean and dirty':[''.join(at(B+0x80+n*STEP)+load(0)+'\n' for n in range(4)),SYNC]+[at(B+0x80+n*STEP)+time(load(0)) for n in (4,5,6,7)]
   +[''.join(at(B+0x80+n*STEP)+store(0)+'\n' for n in range(4,8)),SYNC]+[at(B+0x80+n*STEP)+time(load(0)) for n in (8,9,10,11)],
 'cleaned, invalidated':[at(A+0xe00),load(0)+'\n']+[f'str r6,[r12,#{o:#x}]\n'+time(load(0)) for o in (0x68,0x5c,0x68,0x70)],
}
def case(parts,on):
    body=''.join(parts); n=body.count('[r8],#4'); assert n<P
    ops='ldr r12,=0xE000EF00\n'
    # The last result is the time of the whole, which the lab takes from r1.
    return (ON if on else '')+ops+body+f'movs r4,#0\n.rept {P-n}\n'+KEEP+'.endr\n'+(OFF if on else '')+'ldr r1,[r0]\n'
C=[('registers',''.join(x[1] for x in REGISTERS)+'ldr r1,[r0]\n',4000)]
for k,parts in TIMED.items():
    for on in (1,0): C.append((f'{k}|{on}',case(parts,on),4000))
cs=f.chunks(C,P); W=f.OUT+'/w_k1'; ds=[f.build(i,c,W) for i,c in enumerate(cs)]
fl=f.parse(cs,[f.fluffy(d,f.FL) for d in ds],P)
print(len(C),'sequences in',len(cs),'images')
hw=None
if 'board' in sys.argv:
    runs=[f.parse(cs,[f.board(d) for d in ds],P) for _ in range(3)]
    with open(OUT,'wb') as x: pickle.dump(runs,x)
elif 'dry' not in sys.argv:
    if not os.path.exists(OUT): raise SystemExit(f'{OUT} is not there: use `board` to measure, or `dry` to run Fluffy only')
    with open(OUT,'rb') as x: runs=pickle.load(x)
else: runs=[]
if runs:
    hw=runs[0]; print('runs that differ:',[k for k in hw if any(r[k]!=hw[k] for r in runs)] or 'none')
for i,(n,_) in enumerate(REGISTERS):
    print(f'{n:22} Fluffy {fl["registers"][i]:#010x}'+(f'  board {hw["registers"][i]:#010x}'+('' if hw['registers'][i]==fl['registers'][i] else '  *') if hw else ''))
for k,parts in TIMED.items():
    n=''.join(parts).count('[r8],#4'); print(k)
    for on in (0,1):
        print('  cache','on ' if on else 'off','Fluffy',*(f'{x:4}' for x in fl[f'{k}|{on}'][:n]))
        if hw: print('            board ',*(f'{x:4}' for x in hw[f'{k}|{on}'][:n]))
shutil.rmtree(W)
