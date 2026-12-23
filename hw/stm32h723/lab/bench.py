# SPDX-License-Identifier: Apache-2.0
"""phase image and M13 probes for fit parameters: Fluffy minus board"""
import subprocess,os,struct,sys
from concurrent.futures import ThreadPoolExecutor
import os; ROOT=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'../../..'))
L=os.path.dirname(os.path.abspath(__file__)); S=L
WANT=(112980673,1038014,49680853,19885036,42348061)
def ph(a):
    v,slot=a; out=f'{L}/ph_{slot}.bin'
    if os.path.exists(out): os.remove(out)
    p=subprocess.Popen([os.environ.get('FLUFFY_FIT',ROOT+'/build/gcc/fluffy'),'run','--board',ROOT+'/build/dfu/board.toml','--gdb',str(4300+slot),'--max-cycles','300000000',os.environ['PHASES_ELF']],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,env={**os.environ,'M7FIT':','.join(map(str,v))})
    try:
        import time; time.sleep(.3)
        subprocess.run(['arm-none-eabi-gdb','-nx','-batch',os.environ['PHASES_ELF'],'-ex',f'target remote localhost:{4300+slot}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {out} 0x24009000 0x24009400'],capture_output=True,timeout=100)
    finally: p.kill(); p.wait()
    d=open(out,'rb').read(); c=struct.unpack_from('<7I',d,64)
    return v,[a-b for a,b in zip((c[0],)+c[3:7],WANT)]
def many(V):
    with ThreadPoolExecutor(8) as p: return list(p.map(ph,[(v,i%200) for i,v in enumerate(V)]))
if __name__=='__main__':
    no=(0,0,0,0,4,4,4,4,4,4,4,4)
    V=[(2,14,2)+no+(0,4),(2,14,1)+no+(0,4),(2,14,9)+no+(0,4),(3,13,2)+no+(0,4),(4,14,4,0,0,3,3,1,1,0,2,1,2,2,4,0,4),(5,17,4,0,1,3,4,3,2,1,4,2,2,3,4,2,5)]
    for v,d in many(V): print(v,d)
