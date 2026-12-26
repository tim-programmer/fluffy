# SPDX-License-Identifier: Apache-2.0
"""The instruction cache in time. Used as k1.py. Each block of code runs three times from AXI SRAM, with neither cache on,
with the instruction cache on and invalidated just before, and with both on. Then from ITCM, with neither."""
from kc import *
IOFF=change(CCR,0,IC)+write(0xE000EF50,0)
ION=write(0xE000EF50,0)+change(CCR,IC)
BR=lambda n,skip: ''.join(f'b.w 7{i}f\n.space {skip}\n.balign 32\n7{i}:\n' for i in range(n))
BLOCKS={}
for n in (0,8,16,32,64,128,256): BLOCKS[f'{n} NOP']='nop\n'*n
for n in (8,16,32,64,128,256): BLOCKS[f'{n} NOP.W']='nop.w\n'*n
for n in (8,16,32,64): BLOCKS[f'{n} ADDS, each needs the last']='adds r2,#1\n'*n
for n in (8,32,64): BLOCKS[f'{n} pairs of ADD.W']='add.w r2,r2,#1\nadd.w r4,r4,#1\n'*n
for n in (4,8): BLOCKS[f'{n} UDIV, then 16 NOP.W, twice']=('udiv r2,r2,r5\n'*n+'nop.w\n'*16)*2
for n in (1,2,4,8): BLOCKS[f'{n} branches to the next line']=BR(n,0)
for n in (1,2,4,8): BLOCKS[f'{n} branches over a line']=BR(n,32)
for n in (2,6,14,30): BLOCKS[f'loop of {n} NOP.W, 10 times']='movs r2,#10\n.balign 32\n79:\n'+'nop.w\n'*n+'subs r2,#1\nbne 79b\n'
for m,a in (('DTCM',0x20001000),('AXI SRAM',A)):
    for n in (4,16): BLOCKS[f'{n} loads from {m}, a line each']=(f'ldr r6,={a:#x}\n'+SYNC,''.join(f'ldr.w r3,[r6,#{32*i}]\n' for i in range(n)))
    for n in (4,16): BLOCKS[f'{n} stores to {m}, 3 NOP.W after each']=(f'ldr r6,={a+0x400:#x}\n'+SYNC,''.join(f'str.w r3,[r6,#{4*i}]\nnop.w\nnop.w\nnop.w\n' for i in range(n)))
    BLOCKS[f'8 times a load from {m}, 7 NOP.W']=(f'ldr r6,={a+0x800:#x}\n'+SYNC,''.join(f'ldr.w r3,[r6,#{32*i}]\n'+'nop.w\n'*7 for i in range(8)))
def seq(block,i,d):
    pre,b=block if isinstance(block,tuple) else ('',block)
    return far((ON if d else '')+(ION if i else '')+'movs r5,#3\nldr r2,=0x7fffffff\n'+pre+'mov.w r12,#3\n.balign 32\n80:\ndsb\nisb\nldr r1,[r0]\n'
      +b+'ldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n'
      +f'movs r4,#0\n.rept {P-3}\n'+KEEP+'.endr\n'+(IOFF if i else '')+(OFF if d else '')+'ldr r1,[r0]\n')
size=lambda b: 700+(4*b.count('\n')+64*b.count('.balign') if isinstance(b,str) else 4*b[1].count('\n'))
if __name__=='__main__':
    os.environ['LABAXI']='1'
    C=[(f'{k}|{i}{d}',seq(b,i,d),size(b)) for i,d in ((0,0),(1,0),(1,1)) for k,b in BLOCKS.items()]
    C=[(k,b,s) for k,b,s in C]; fl,runs=go(C,'k3',45000)
    del os.environ['LABAXI']
    fi,ri=go([(k,seq(b,0,0),size(b)) for k,b in BLOCKS.items()],'k3_itcm')
    print(f'{"":42}{"none, AXI SRAM":>16}{"Fluffy":>14}{"instructions":>16}{"both":>16}{"ITCM":>16}{"Fluffy":>14}')
    r=(runs or [fl])[0]; t=(ri or [fi])[0]; g=lambda x: ' '.join(f'{v:4}' for v in x[:3])
    for k in BLOCKS: print(f'{k:42}  {g(r[k+"|00"])}  {g(fl[k+"|00"])}  {g(r[k+"|10"])}  {g(r[k+"|11"])}  {g(t[k])}  {g(fi[k])}')
