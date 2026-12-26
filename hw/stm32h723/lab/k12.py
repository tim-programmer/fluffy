# SPDX-License-Identifier: Apache-2.0
"""A barrier after an exception return, with the caches on and off. Used as k8.py."""
from k8 import *
def cases(): return [case(f'{"".join(p)}|{i}{d}|{n} {b}',i,d,basic=b,post=q,hb='nop;'*h,**place(*p)) for p in (('T','T','T'),('A','A','A')) for i,d in ((0,0),(1,1)) for n,q,h in (('none','',4),('dsb','dsb;',4),('dsb 20','dsb;',20),('dmb','dmb;',4)) for b in (0,1)]
if __name__=='__main__': main('k12',cases)
