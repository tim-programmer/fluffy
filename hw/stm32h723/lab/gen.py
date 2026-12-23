# SPDX-License-Identifier: Apache-2.0
"""Random instruction sequences for the lab."""
import random
from lab import run
# class: (template, sources by role, dest)
P=['r2','r4','r5','r7']
def ins(c,rng):
    d,a,b=(rng.choice(P) for _ in range(3))
    B=lambda:rng.choice(['r6','r12'])
    n=c
    return {
 'alu':lambda:(f'add.w {d},{a},#1',d,[('n',a)]), 'alu2':lambda:(f'eor.w {d},{a},{b}',d,[('n',a),('n',b)]),
 'shf':lambda:(f'eor.w {d},{a},{b},lsr #1',d,[('n',a),('s',b)]), 'lsl':lambda:(f'lsls {d},{a},#1',d,[('n',a)]),
 'bfx':lambda:(f'sbfx {d},{a},#0,#1',d,[('n',a)]),'ext':lambda:(f'uxtb {d},{a}',d,[('n',a)]),'rev':lambda:(f'rev {d},{a}',d,[('n',a)]),
 'mul':lambda:(f'mul {d},{a},{b}',d,[('n',a),('n',b)]),'mla':lambda:(f'mla {d},{a},{b},{P[(P.index(a)+1)%4]}',d,[('n',a),('n',b),('c',P[(P.index(a)+1)%4])]),
 'cmp':lambda:(f'cmp.w {a},{b}','F',[('n',a),('n',b)]),'nop':lambda:('nop',None,[]),
 'ldr':lambda:(lambda x:(f'ldr.w {d},[{x}]',d,[('b',x)]))(B()),'ldr4':lambda:(lambda x:(f'ldr.w {d},[{x},#4]',d,[('b',x)]))(B()),
 'ldrh':lambda:(lambda x:(f'ldrh.w {d},[{x}]',d,[('b',x)]))(B()),
 'str':lambda:(lambda x:(f'str.w {a},[{x},#64]',None,[('d',a),('b',x)]))(B()),
 'ldrx':lambda:(lambda x:(f'ldr.w {d},[{x},r3,lsl #2]',d,[('b',x),('b','r3')]))(B()),'strx':lambda:(lambda x:(f'str.w {a},[{x},r3,lsl #2]',None,[('d',a),('b',x),('b','r3')]))(B()),
 'addx':lambda:('add.w r3,r3,#0','r3',[('n','r3')]),'orrx':lambda:('orr.w r3,r3,#2','r3',[('n','r3')]),
 'ldrpost':lambda:(lambda x:(f'ldr.w {d},[{x}],#8',d,[('b',x)],x))(B()),'strpost':lambda:(lambda x:(f'str.w {a},[{x}],#8',None,[('d',a),('b',x)],x))(B()),'strpre':lambda:(lambda x:(f'str.w {a},[{x},#8]!',None,[('d',a),('b',x)],x))(B()),
 'strb':lambda:(lambda x:(f'strb.w {a},[{x},#64]',None,[('d',a),('b',x)]))(B()),'ldrd':lambda:(lambda x:(f'ldrd r4,r5,[{x}]','r4',[('b',x)]))(B()),'strd':lambda:(lambda x:(f'strd r4,r5,[{x},#64]',None,[('d','r4'),('d','r5'),('b',x)]))(B()),
 'addb':lambda:(lambda x:(f'add.w {x},{x},#0',x,[('n',x)]))(B()),'ldrb':lambda:(lambda x:(f'ldr.w {x},[{x}]',x,[('b',x)]))(B()),
 }[c]()
C1=['alu','alu2','shf','lsl','bfx','ext','rev','mul','mla','cmp','nop']
def program(rng,classes,n): 
    return [(c,)+ins(c,rng) for c in (rng.choice(classes) for _ in range(n))]
MV=[('nop','movs r3,#2',None,[])]
NOPS=[('nop','nop',None,[])]
def pbatch(seed,classes,count,lens=(2,7),reps=2,actlr=0):
    rng=random.Random(seed); ps=[program(rng,classes,rng.randint(*lens)) for _ in range(count)]
    return measure(ps,reps,actlr)
def measure(ps,reps=2,actlr=0):
    ps=[MV+NOPS*6+p+NOPS*8 for p in ps]
    r=run([(str(i),';'.join(x[1] for x in p),0,actlr) for i,p in enumerate(ps)],reps)
    return [(p,r[str(i)][1]-1) for i,p in enumerate(ps)]
def batch(seed,classes,count,lens=(2,7),reps=2,actlr=0,filt=None):
    rng=random.Random(seed); ps=[]
    while len(ps)<count: ps.append(program(rng,classes,rng.randint(*lens)))
    r=run([(str(i),';'.join(x[1] for x in p),0,actlr) for i,p in enumerate(ps)],reps)
    return [(p,r[str(i)][1]-1) for i,p in enumerate(ps)]
