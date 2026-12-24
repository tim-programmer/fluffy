# SPDX-License-Identifier: Apache-2.0
from pat import *
C=[];K=(0,1,2,3,4,5,6,8,10,12,14,16,18,20,24,30)
def row(n,ps): C.extend(case((n,i),body(p),'axi',0) for i,p in enumerate(ps))
far='?b0 ?b7 ?c0 ?e0 ?h0 %'.split()
row('a0 .... load at b0 b7 c0 e0 h0 1024',['a0'+'....'+x for x in far])
row('A0 .... same',['A0'+'....'+x for x in far]); row('a1 .... same',['a1....'+x for x in far]); row('a0 (no gap) same',['a0'+x for x in far])
row('no store',['....'+x for x in far]); row('a0 ! same',['a0!....'+x for x in far])
row('a0....x1..x2 then again',['a0....?e0'+'..?e0'*i for i in range(6)])
row('a0a0 a0b0 a0b0c0.. then e0',[p+'....?e0' for p in ('a0a0','a0a1','a0b0','a0b0c0','A0A1A2','A0A1A2A3','A0B0C0D0','e1','e1a0')])
row('a0 .. ldrd/ldm2-8 of e',['a0....'+x for x in ('#e0','&e02','&e03','&e04','&e08','&e12','&e13','&e14','&e16')])
row('nothing ldrd/ldm2-8 of e',['....'+x for x in ('#e0','&e02','&e03','&e04','&e08','&e12','&e13','&e14','&e16')])
row('partly: a0 then',['a0....'+x for x in ('#a0','&a02','&a03','&a04','&a12','&a13')])
row('partly: A0A1 then',['A0A1....'+x for x in ('#a0','#a1','&a03','&a04','&a05','&a06','&a08','&a14','&a22','&a24','&a32')])
row('spans: A3B0 then',['A3B0....'+x for x in ('#a3','&a62','&a64','&a73','&a72')])
for P in ('A0A1A2A3','A2A3B0B1','A0A1B0B1','A0B0C0D0','A1A2A3B0','A0A1A2A3B0B1B2B3','B0B1B2B3A0A1A2A3','A0A1A2A3B0B1B2B3C0C1C2C3'):
    for l in sorted({t[0].lower() for t in toks(P)}|{'g'}): 
        w=[t for t in toks(P) if t[0].lower()==l]; w=2*int(w[0][1]) if w else 0
        row(f'{P} k ?{l}{w}',[P+'.'*k+f'?{l}{w}' for k in K])
row('A..A3 k &a04',['A0A1A2A3'+'.'*k+'&a04' for k in K]); row('A..A3 k &a08',['A0A1A2A3'+'.'*k+'&a08' for k in K]); row('A..A3 k ?a7',['A0A1A2A3'+'.'*k+'?a7' for k in K])
row('A0A1A2 k &a06',['A0A1A2'+'.'*k+'&a06' for k in K])
row('a0a1a2a3a4 k &a05',['a0a1a2a3a4'+'.'*k+'&a05' for k in K]); row('a0b0c0d0 k ?a0',['a0b0c0d0'+'.'*k+'?a0' for k in K])
a,f=measure(C,'m6'); rows(a,f)
