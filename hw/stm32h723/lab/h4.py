# SPDX-License-Identifier: Apache-2.0
# h3.py with lines of two and three doublewords, not full, that go when their time comes
import ex,sys,fastrun
C=[]; sd=lambda o:f'strd r2,r3,[r11,#{o}];'; sw=lambda o:f'str.w r2,[r11,#{o}];'
ST={'2dw':sd(0)+sd(8),'3dw':sd(0)+sd(8)+sd(16),'3w':sw(0)+sw(8)+sw(16),'6w':''.join(sw(4*i) for i in range(6)),'3+1':sd(0)+sd(8)+sd(16)+sd(32)}
N=range(210,262,2); V=[('dtcm','axi'),('axi','itcm'),('axi','axi')]
for v,h in V:
    for s in ST:
        for n in N: c=ex.case((s,v,h,n),pre=ST[s]+'nop;'*n,vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400;'); C.append((c[0],c[1],900+2*n))
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'h4')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
    d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]; print('exact',sum(x==0 for x in d),'of',len(d),'error',sum(map(abs,d)),'unsteady',sum(A[k][i][1]!='' for k in a for i in (0,1)))
    for s in ST:
        for v,h in V:
            for n_,X in (('board',A),('model',F)): print(f'{s:4} {v:4} {h:4} {n_}',' '.join(f'{X[s,v,h,n][0][0]-n//2:2}' for n in N))
