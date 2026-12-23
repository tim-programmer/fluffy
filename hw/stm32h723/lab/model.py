# SPDX-License-Identifier: Apache-2.0
"""Issue model of the Cortex-M7, fitted to gen.py's programs on an STM32H723."""
import sys, collections
SIMD={'bfx','ext','rev'}; SH={'shf','bfx','rev'}; MAC={'mul','mla'}
def need(c,role):
    if c=='mla' and role=='c': return 2
    if c in MAC: return 1
    if c in('bfx','rev'): return 0
    if c=='shf' and role=='s': return 0
    if role=='b': return 0
    if role=='d': return 3
    return 1
class S: pass
def report(data,sim,k=25):
    bad=[(len(p),p,m) for p,m in data if sim(p)!=m]
    print(len(data),'bad',len(bad),collections.Counter(m-sim(p) for p,m in data))
    for n,p,m in sorted(bad,key=lambda x:x[0])[:k]: print('chip',m,'sim',sim(p),' | '.join(x[1] for x in (p[7:-8] if p[0][0]=='nop' and p[-1][0]=='nop' and len(p)>15 else p)))
LD={'ldr','ldr4','ldrh','ldrb','ldrx','ldrpost'}; ST={'str','strb','strx','strpost','strpre'}; SOLO={'ldrd','strd'}
bank=lambda c:c=='ldr4'
def sim(p,trace=False):
    ready={}; T=0; out=[(0,'')]
    first=S(); first.c='ldr'; first.d='r1'; first.src=[]; first.early=False; first.waw=False
    slot=[first]; prev=first
    for i,x in enumerate(list(p)+[('ldr','',None,[])]):
        c,txt,d,src=x[:4]; wb=x[4] if len(x)>4 else None
        # a shift in the first slot gives up EX1 when a shifted operand follows it
        if c=='shf' and len(slot)==1 and slot[0].c=='lsl' and slot[0].early:
            o=slot[0]; o.early=False; ready[o.d]=(T+2,'lsl')
        def ok(t,sl):
            if len(sl)>=2: return False
            o=sl[0] if sl else None
            if o:
                if c in SOLO or o.c in SOLO: return False
                if c in SIMD: return False
                if c in SH and o.c in SH: return False
                if c in MAC and o.c in MAC: return False
                if (c in ST and o.c in MAC) or(c in MAC and o.c in ST): return False
                if c=='lsl' and o.c=='lsl' and not o.early: return False
                if c in LD and o.c in LD and bank(c)==bank(o.c): return False
                if c in LD and o.c in LD and any(ready.get(r,(-9,''))[0]==t and ready[r][1] in LD for ro,r in list(src)+o.src if ro=='b'): return False
                if c in ST and o.c in ST: return False
                if o.waw and any(r==o.d for _,r in src): return False
            for role,r in src:
                rd=ready.get(r,(-9,''))
                n=need(c,role)
                if rd[0]>t+n: return False
                if rd[1]=='rev' and n==0 and rd[0]+1>t: return False
            return True
        t,sl=T,slot
        while not ok(t,sl): t+=1; sl=[]
        o=sl[0] if sl else None
        rdy=all(ready.get(r,(-9,))[0]<=t for _,r in src)
        s=S(); s.c=c; s.d=d; s.src=src
        s.early=rdy and ((c=='lsl' and not(o and o.c in SH)) or (c in('alu','addb','addx') and not sl) or c=='rev')
        lat={'mul':3,'mla':3,'ldrh':3}.get(c,1 if s.early else 2)
        if o and o.c=='lsl' and c=='shf': ready[o.d]=(t+3,'lsl')
        s.waw=bool(d) and ready.get(d,(-9,))[0]>t+1
        if d: ready[d]=(t+lat,c)
        if c=='ldrd': ready['r4']=ready['r5']=(t+2,c)
        if wb: ready[wb]=(t+1,'wb')
        T,slot=t,sl+[s]; out.append((t,txt))
    if trace: print(out)
    return T-1

MEM=['alu','alu2','nop','ldr','ldr4','ldrh','str','addb','ldrb']
if __name__=='__main__':
    from gen import batch, pbatch, C1
    seed=int(sys.argv[1]) if len(sys.argv)>1 else 1000
    report(batch(seed,C1,450)+batch(seed+1,C1,450),sim,8)
    report(pbatch(seed+2,MEM,420,(2,6))+pbatch(seed+3,MEM,420,(2,6)),sim,8)
