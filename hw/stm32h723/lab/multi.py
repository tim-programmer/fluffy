# SPDX-License-Identifier: Apache-2.0
"""samples that each return P words: name, body storing them itself through [r8],#4"""
import lab,struct,re
from flf import fboard
def mrun(samples,P,fluffy=False):
    b=lab.board
    if fluffy: lab.board=fboard
    out={}
    try:
        cur=[];size=0;chunks=[]
        for s in samples:
            n=s[2]
            if size+n>50000 or (len(cur)+1)*(P+1)>4000: chunks.append(cur);cur=[];size=0
            cur.append(s);size+=n
        chunks.append(cur)
        for c in chunks:
            lab.build([(n,b) for n,b,_ in c],1); d=lab.board()
            w=struct.unpack('<4096I',d); assert w[0]==0x4d37524d and not w[1]&0x30000,hex(w[1])
            for i,s in enumerate(c): out[s[0]]=w[4+i*(P+1):4+i*(P+1)+P]
    finally: lab.board=b
    return out
