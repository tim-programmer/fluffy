# SPDX-License-Identifier: Apache-2.0
"""Runs the lab's programs in Fluffy: frun(samples,reps) as lab.run, never cached."""
import subprocess,struct,os,re,time
import lab
import os; ROOT=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'../../..'))
FL=os.environ.get('FLUFFY',ROOT+'/build/gcc/fluffy')
L=lab.L
PORT=3391
def fboard():
    global PORT
    PORT+=1
    p=subprocess.Popen([FL,'run','--board',L+'/board.toml','--gdb',str(PORT),'--max-cycles','30000000',L+'/lab.elf'],stdout=subprocess.DEVNULL,stderr=open(os.environ.get('FLERR','/dev/null'),'w'))
    try:
        time.sleep(.3)
        r=subprocess.run(['arm-none-eabi-gdb','-nx','-batch',L+'/lab.elf','-ex',f'target remote localhost:{PORT}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {L}/fres.bin 0x24018000 0x2401c000'],capture_output=True,text=True,timeout=60)
    finally: p.kill()
    return open(L+'/fres.bin','rb').read()
def frun(samples,reps=3):
    b=lab.board; lab.board=fboard
    try: return lab.run(samples,reps,cache=False)
    finally: lab.board=b
