# SPDX-License-Identifier: Apache-2.0
"""The caches: their registers, and what the first accesses to AXI SRAM cost with the data cache on.

    k1.py dry     Fluffy only: do this first
    k1.py board   measure, and save in build/lab
    k1.py         compare Fluffy with what was saved

The code runs from ITCM. Each sequence invalidates the data cache before it turns it on, and turns it off and
cleans it at its end, so the bootloader finds the caches as it left them. Only RAM is written."""
from kc import *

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
C=[('registers',far(''.join(x[1] for x in REGISTERS)+'ldr r1,[r0]\n'),4000)]
for k,parts in TIMED.items():
    for on in (1,0): C.append((f'{k}|{on}',case(parts,on),4000))
fl,runs=go(C,'k1'); hw=runs[0] if runs else None
for i,(n,_) in enumerate(REGISTERS):
    print(f'{n:22} Fluffy {fl["registers"][i]:#010x}'+(f'  board {hw["registers"][i]:#010x}'+('' if hw['registers'][i]==fl['registers'][i] else '  *') if hw else ''))
for k,parts in TIMED.items():
    n=''.join(parts).count('[r8],#4'); print(k)
    for on in (0,1):
        print('  cache','on ' if on else 'off','Fluffy',*(f'{x:4}' for x in fl[f'{k}|{on}'][:n]))
        if hw: print('            board ',*(f'{x:4}' for x in hw[f'{k}|{on}'][:n]))
