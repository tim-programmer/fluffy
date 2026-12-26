# SPDX-License-Identifier: Apache-2.0
"""Exceptions with the caches on. Used as k1.py. Each of ex.case()'s sequences runs five times: the first finds nothing in
the caches. Letters: where the vectors, the handler and the stack are, A for AXI SRAM and T for tightly coupled memory."""
import ex
from k3 import *
def caches(i,d): return ((ON if d else '')+(ION if i else ''),(IOFF if i else '')+(OFF if d else ''))
BASIC='movs r3,#0\nmsr control,r3\nisb\n'      # Without floating-point state to make room for.
PEND='ldr r7,=0xe000ed04\nldr r11,=0x10000000\n'
def case(key,i,d,basic=1,setup='',**a):
    on,off=caches(i,d); k,b,_=ex.case((key,),setup=on+(BASIC if basic else '')+PEND+setup,fin=off,**a); return key,far(b)+f'\nmovs r4,#0\n.rept {P-10}\n{KEEP}.endr\n',1100
PLACES=[(v,h,s) for v in 'TA' for h in 'TA' for s in 'TA']
def place(v,h,s): return dict(vt={'T':'dtcm','A':'axi'}[v],hat={'T':'itcm','A':'axi'}[h],sp={'T':'dtcm','A':'axi'}[s])
KINDS={'svc':{},'room for fp':dict(basic=0),'pop':dict(hb='push {r2,lr}; nop; nop;',ret='pop {r2,pc};'),'40 nop':dict(hb='nop;'*40),
 'pendsv':dict(trig='str.w r11,[r7]; dsb; isb;'),'frame +8':dict(sub=24),'frame +16':dict(sub=16),'frame +24':dict(sub=8)}
def cases(): return [case(f'{"".join(p)}|{i}{d}|{n}',i,d,**{**place(*p),**k}) for p in PLACES for i,d in ((0,0),(1,0),(0,1),(1,1)) for n,k in KINDS.items() if p[2]=='A' or 'frame' not in n]
def table(fl,runs,rows):
    r=(runs or [fl])[0]; bad=0
    for k in rows:
        g=lambda v: ' '.join(f'{x:3}' for x in v[0:10:2])+' /'+' '.join(f'{x:3}' for x in v[1:10:2])
        b=r[k][:10]!=fl[k][:10]; bad+=b; print(f'{k:26} {g(r[k])}'+(f'   Fluffy {g(fl[k])}' if b else ''))
    print(bad,'of',len(rows),'differ')
def main(name,make,limit=36000):
    for code in ('itcm','axi'):
        if code=='axi': os.environ['LABAXI']='1'
        else: os.environ.pop('LABAXI',None)
        C=make(); print('== code in',code); fl,runs=go(C,f'{name}_{code}',limit)
        if 'quiet' not in sys.argv: table(fl,runs,[c[0] for c in C])
if __name__=='__main__': main('k8',cases)
