# SPDX-License-Identifier: Apache-2.0
"""The data cache in time, with code in ITCM and data in AXI SRAM. Used as k1.py. Each number is the cycles between two
reads of the counter, each with lines of its own that are not in the cache at first."""
from kc import *
N=range(0,16)
D='adds r2,#1\n'
SLOT=[0]
def fresh(n=4):                       # n lines that nothing used yet, in the 16 KB at A.
    a=A+32*SLOT[0]; SLOT[0]+=n; assert SLOT[0]<=512; return at(a)
ld=lambda n,r=3: f'ldr.w r{r},[r6,#{n}]\n'
st=lambda n,r=3: f'str.w r{r},[r6,#{n}]\n'
T={}
def row(name,items,on=1,pre='',size=4):
    """items: (before, timed) or just timed. Each on fresh lines."""
    SLOT[0]=0
    T[name]=([pre]+[x for i in items for x in (fresh(size),i[0] if isinstance(i,tuple) else '',time(i[1] if isinstance(i,tuple) else i))],len(items),on)
# A miss, then a load of another part of the line n cycles later.
for first in (0,16):
    for k in (4,8,16,24,32):
        k2=k if first==0 else {4:20,8:24,16:0,24:8,32:32}[k]
        row(f'load {first}, +n, load {k2}',[ld(first)+D*n+ld(k2,5) for n in N])
row('load 0, +n, load 64, +n, load 96',[ld(0)+D*n+ld(64,5)+D*n+ld(96,7) for n in N])
row('n misses in a row',[''.join(ld(32*i) for i in range(n)) for n in range(0,17)],size=17)
row('n misses, then use of each',[''.join(ld(32*i)+'adds r2,r3\n' for i in range(n)) for n in range(0,17)],size=17)
row('n words in a row, all missed',[''.join(ld(4*i) for i in range(n)) for n in range(0,17)])
WARM=''.join(ld(4*i) for i in range(0,32,8))+SYNC
row('n words in a row, hits',[(WARM,''.join(ld(4*i) for i in range(n))) for n in range(0,17)])
row('hit, +n, use',[(WARM,ld(0)+'nop\n'*n+'adds r2,r3\n') for n in range(8)])
row('chain of n loads, hits',[(WARM+'mov r5,r6\nstr r5,[r6]\n'+SYNC,'ldr r5,[r5]\n'*n) for n in range(0,9)])
row('LDM of n, missed',['ldm r6,{'+','.join(('r2','r3','r4','r5','r7','r12','lr')[:n])+'}\n' for n in range(2,7)])
row('LDM of n, hits',[(WARM,'ldm r6,{'+','.join(('r2','r3','r4','r5','r7','r12','lr')[:n])+'}\n') for n in range(2,7)])
# Stores.
row('n words stored in a row, missed',[''.join(st(4*i) for i in range(n)) for n in range(0,17)])
row('n words stored in a row, hits',[(WARM,''.join(st(4*i) for i in range(n))) for n in range(0,17)])
row('n lines, a word stored in each',[''.join(st(32*i) for i in range(n)) for n in range(0,17)],size=17)
row('the same, then DSB',[''.join(st(32*i) for i in range(n))+'dsb\n' for n in range(0,17)],size=17)
row('n words stored, hits, then DSB',[(WARM,''.join(st(4*i) for i in range(n))+'dsb\n') for n in range(0,17)])
row('store missed, +n, load it',[st(0)+D*n+ld(0,5) for n in N])
row('store missed, +n, load 24',[st(0)+D*n+ld(24,5) for n in N])
row('store missed, +n, load 64',[st(0)+D*n+ld(64,5) for n in N])
row('store hit, +n, load it',[(WARM,st(0)+D*n+ld(0,5)) for n in N])
row('store hit, +n, load 24',[(WARM,st(0)+D*n+ld(24,5)) for n in N])
row('byte store hit, +n, load it',[(WARM,'strb.w r3,[r6]\n'+D*n+ld(0,5)) for n in N])
# n whole lines written, and then which of the last were put in the cache.
SET='91: str r3,[r7],#4\nstr r3,[r7],#4\nstr r3,[r7],#4\nstr r3,[r7],#4\nsubs r4,#1\nbne 91b\n'
for op,what in ((SET,'words'),(SET.replace('str r3,[r7],#4','strd r3,r5,[r7],#8'),'doublewords')):
    k=2 if what=='words' else 1
    T[f'n lines set by {what}']=([''.join(at(B+0x2000*i)+f'mov r7,r6\n'+time(f'movs r4,#{n*k}\n'+op)+OFF+ON for i,n in enumerate((1,2,3,4,5,6,8,16,32,64,128)))],11,1)
    T[f'is line n of 16 there, set by {what}']=([at(B)+f'mov r7,r6\nmovs r4,#{16*k}\n'+op+SYNC]+[time(ld(32*i)) for i in range(16)],16,1)
# Eight sets with four clean or dirty lines each, then a load of a fifth in each of n.
def full(dirty): return ''.join(at(B+w*STEP)+''.join((st if dirty else ld)(32*i) for i in range(16)) for w in range(4))+SYNC
for dirty in (0,1):
    p=[]
    for n in (1,2,3,4,8,16): p+=[full(dirty),at(B+4*STEP),time(''.join(ld(32*i) for i in range(n))),OFF+ON]
    for n in (1,2,3,4,8,16): p+=[full(dirty),at(B+4*STEP),time(''.join(ld(32*i) for i in range(n))+'dsb\n'),OFF+ON]
    T[f'n misses that push out {"dirty" if dirty else "clean"} lines; then with DSB']=(p,12,1)
# The MPU's attributes, by region 15 over the 16 KB at A.
def region(tex,s,c,b): return f'ldr r4,=0xE000ED98\nmovs r5,#15\nstr r5,[r4]\nldr r5,={A:#x}\nstr r5,[r4,#4]\nldr r5,={3<<24|tex<<19|s<<18|c<<17|b<<16|13<<1|1:#x}\nstr r5,[r4,#8]\nmovs r5,#5\nstr r5,[r4,#-4]\n'+SYNC
NOMPU='ldr r4,=0xE000ED94\nmovs r5,#0\nstr r5,[r4]\n'+SYNC
KINDS={'write-back, write-allocate':(1,0,1,1),'write-back, no write-allocate':(0,0,1,1),'write-through':(0,0,1,0),'not cacheable':(1,0,0,0),
       'write-back, shared':(1,1,1,1),'device':(0,0,0,1),'strongly ordered':(0,0,0,0)}
EACH=[('load',ld(0)),('again',(WARM,ld(0))),('store',st(0)),('store, load it',st(0)+ld(0,5)),('store, then a load of it',(st(0)+SYNC,ld(0))),
      ('store hit, DSB',(WARM,st(0)+'dsb\n')),('store missed, DSB',st(0)+'dsb\n'),('4 stores in a line',''.join(st(4*i) for i in range(4))),
      ('8 lines stored',''.join(st(32*i) for i in range(8))),('4 loads in a line',''.join(ld(4*i) for i in range(4))),('4 lines loaded',''.join(ld(32*i) for i in range(4)))]
for k,v in KINDS.items():
    for on in (1,0): row(f'{k}, cache {"on" if on else "off"}',[x[1] for x in EACH],on,region(*v),size=8)
    for on in (1,0): T[f'{k}, cache {"on" if on else "off"}'][0].append(NOMPU)
C=[(k,case(p,on),9000) for k,(p,n,on) in T.items()]
if __name__=='__main__':
    fl,runs=go(C,'k2'); r=(runs or [fl])[0]
    for k,(p,n,on) in T.items():
        if k==next(iter(KINDS))+', cache on': print('\nAttributes: '+', '.join(x[0] for x in EACH))
        print(f'{k:52}',*(f'{x:3}' for x in r[k][:n]))
