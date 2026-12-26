# SPDX-License-Identifier: Apache-2.0
"""Other clocks than the bootloader's. CLOCK in the environment has lab.S set one for the probes, and put everything back
before the bootloader runs again: 1 is the core at 64 MHz with AXI at 32, 2 both at 84, 3 the core at 168 with AXI at 84.
The core voltage stays as it is, which allows no more than 170 and 85. Any script here takes CLOCK for the board, but
Fluffy has no such registers. `r1.py board` measures AXI SRAM with k3.py's blocks and f1.py's loads and shows that the
clock registers are put back; `r1.py flash` measures f1.py's cases, whose image must be in flash. `r1.py csv FILE` writes
both, and with nothing it says which clocks agree."""
import f1,k3
from f1 import *
MODES={'':'64/64','1':'64/32','2':'84/84','3':'168/84'}
LEFT=['RCC_CR','RCC_CFGR','RCC_D1CFGR','RCC_PLLCKSELR','RCC_PLLCFGR','RCC_PLL1DIVR','PWR_D3CR','FLASH_ACR']
ACRS=(0x22,0x33)                      # AXI at 84 MHz needs at least 2 wait states.
def regs(): return measure([('regs',far(''.join(read(REGS[a]) for a in LEFT)+f'movs r4,#0\n.rept {P-8}\n'+KEEP+'.endr\n'),900)],'r1r')[0]['regs'][:8]
def save(name,r):
    with open(f'{f.OUT}/{name}.pkl','wb') as x: pickle.dump(r,x)
def load(name):
    with open(f'{f.OUT}/{name}.pkl','rb') as x: return pickle.load(x)
def results():
    """{(clock, sequence): three runs}"""
    out={}
    for c,(l,k) in load('r1').items():
        out.update({(MODES[c],'data|axi|'+n.split('|',2)[2]):v[2:5] for n,v in l[0].items()})
        out.update({(MODES[c],f'code|axi|{n.split("|")[1]}|{n.split("|")[0]}'):v[:3] for n,v in k[0].items()})
    for c,r in load('r1_flash').items(): out.update({(MODES[c],n):v[2:5] for n,v in r.items()})
    out.update({('64/64',n):v[2:5] for n,v in load('f1')[0].items() if n.split('|')[1]=='33'})
    return out
if __name__=='__main__':
    if 'board' in sys.argv:
        os.environ.setdefault('RUNS','2'); res={}; os.environ['CLOCK']=''; first=regs()
        L=[(f'data|axi|0{d}|{k}',wrap(f'ldr r6,={B:#x}\nmov.w r12,#3\n.balign 32\n80:\ndsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\nsubs.w r12,r12,#1\nbne.w 80b\n',3,0,d),1000) for d in (0,1) for k,b in LOADS.items()]
        K=[(f'{k}|{i}{d}',k3.seq(b,i,d),k3.size(b)) for i,d in ((0,0),(1,0),(1,1)) for k,b in k3.BLOCKS.items()]
        for c in MODES:
            os.environ['CLOCK']=c; print(MODES[c],' '.join(f'{v:08x}' for v in regs())); l=measure(L,'r1l')
            os.environ['LABAXI']='1'; k=measure(K,'r1k'); del os.environ['LABAXI']
            res[c]=(l,k); os.environ['CLOCK']=''; assert regs()==first,'the clock registers were not put back'
        save('r1',res)
    elif 'flash' in sys.argv:
        os.environ.setdefault('RUNS','1'); res={}
        for c in ('1','2','3'): os.environ['CLOCK']=c; res[c]=measure(cases(ACRS),'r1f')[0]
        save('r1_flash',res)
    elif 'csv' in sys.argv:
        with open(sys.argv[-1],'w') as x:
            x.write('core_mhz,axi_mhz,from,flash_acr,caches_id,sequence,run1,run2,run3\n')
            for (c,n),v in results().items():
                k,a,i,s=n.split('|'); fl=a!='axi'
                x.write(f'{c.replace("/",",")},{k} {"flash" if fl else "AXI SRAM"},{"0x"+a if fl else ""},{i},{chr(34)+s+chr(34) if "," in s else s},{",".join(map(str,v))}\n')
    else:
        r=results()
        for a,b in (('64/64','84/84'),('64/32','168/84'),('64/64','64/32')):
            ks=[n for c,n in r if c==a and (b,n) in r]; bad=[n for n in ks if r[a,n]!=r[b,n]]
            print(f'{a} and {b}: {len(ks)-len(bad)} of {len(ks)} the same, largest difference {max((abs(x-y) for n in bad for x,y in zip(r[a,n],r[b,n])),default=0)}')
