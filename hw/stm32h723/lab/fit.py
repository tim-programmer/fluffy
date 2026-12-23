# SPDX-License-Identifier: Apache-2.0
import subprocess,struct,os,shutil,pickle,time,sys
import lab
import multiprocessing
Pool=multiprocessing.get_context('fork').Pool
import os; ROOT=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'../../..'))
L=lab.L; FL=os.environ.get('FLUFFY_FIT',ROOT+'/build/gcc/fluffy')
import port,dws2,rl
D={'rl':(rl.S,'rl.pkl',None),'br':(dws2.S,'port3.pkl',1),'port':([(f'{k}|{h}',port.T(f'x{i}{h}',a,b),500) for i,(k,b) in enumerate(port.B.items()) for h,a in (('i',0x9000),('d',0x20001000)) if h=='i' and not k.startswith('(s+')],'port3.pkl',0)}
def prep():
    for n,(S,p,i) in D.items():
        lab.build([(x[0],x[1]) for x in S],1); shutil.copy(L+'/lab.elf',f'{L}/fit_{n}.elf')
C={}
for n,(S,p,i) in D.items():
    c=pickle.load(open(p,'rb')); C[n]=c if i is None else c[i]
def one(n,v,slot):
    port_=4000+slot; out=f'{L}/fit_{slot}.bin'
    if os.path.exists(out): os.remove(out)
    p=subprocess.Popen([FL,'run','--board',L+'/board.toml','--gdb',str(port_),'--max-cycles','30000000',f'{L}/fit_{n}.elf'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,env={**os.environ,'M7FIT':','.join(map(str,v))})
    try:
        for _ in range(3):
            time.sleep(.15)
            subprocess.run(['arm-none-eabi-gdb','-nx','-batch',f'{L}/fit_{n}.elf','-ex',f'target remote localhost:{port_}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {out} 0x24018000 0x2401c000'],capture_output=True,timeout=60)
            if os.path.exists(out): break
    finally: p.kill(); p.wait()
    w=struct.unpack('<4096I',open(out,'rb').read())
    return {s[0]:w[4+j*6:4+j*6+5] for j,s in enumerate(D[n][0])}
def score(a):
    v,slot=a; r={}
    for n in D:
        o=one(n,v,slot); 
        k=[(C[n][x][4],o[x][4]) for x in o if not x.startswith('(s+')]
        r[n]=(sum(a!=b for a,b in k),sum(abs(a-b) for a,b in k))
    return r['rl'][0]+r['br'][0]+r['port'][0],sum(x[1] for x in r.values()),v,r
def many(V):
    with Pool(12) as p: return sorted(p.map(score,[(v,i%240) for i,v in enumerate(V)],1),key=lambda x:x[:2])
if __name__=='__main__':
    prep()
    t=time.time(); print(score(((5,17,4,0,0,0,0,1,1,2,4,0,1,1,4),0)),time.time()-t)
