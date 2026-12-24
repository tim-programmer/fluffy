# SPDX-License-Identifier: Apache-2.0
# exception entry as a write to AXI SRAM comes due: stores, n NOPs, SVC. Vectors and handler each in TCM or AXI SRAM, stack in DTCM
import ex,sys,fastrun
C=[]; ST={'str':'str.w r2,[r11];','strd':'strd r2,r3,[r11];','two':'str.w r2,[r11];str.w r2,[r11,#32];','strd4':''.join(f'strd r2,r3,[r11,#{8*i}];' for i in range(4)),'none':''}
N={'str':range(196,284,2),'strd':range(196,284,2),'two':range(196,284,2),'strd4':range(0,40,2),'none':(0,1,200,240)}
V=[(v,h) for v in ('dtcm','axi') for h in ('itcm','axi')]
for v,h in V:
    for s in ST:
        for n in N[s]:
            c=ex.case((s,v,h,n),pre=ST[s]+'nop;'*n,vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400;'); C.append((c[0],c[1],900+2*n))
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'h3')
    if 'dry' in sys.argv: print(len(a),'cases'); sys.exit()
    A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
    d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]; print('exact',sum(x==0 for x in d),'of',len(d),'error',sum(map(abs,d)),'unsteady',sum(A[k][i][1]!='' for k in a for i in (0,1)))
    for s in ST:
        print(s,'entry less the NOPs, from',N[s][0])
        for v,h in V:
            for i,w in enumerate(('entry','return')): print(f' {v:4} {h:4} {w:6}',' '.join(f'{A[s,v,h,n][i][0]-(n//2 if i==0 else 0):2}' for n in N[s]),'| model',*sorted({F[s,v,h,n][i][0]-(n//2 if i==0 else 0) for n in N[s]}))
