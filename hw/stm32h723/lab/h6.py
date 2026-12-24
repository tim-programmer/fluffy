# SPDX-License-Identifier: Apache-2.0
# w doublewords wait as an SVC comes n NOPs later, with the frame in DTCM: does the frame make them go? All in ITCM but the vectors, or the handler
import ex,sys,fastrun
C=[]; N=(0,1,2,3,4,6,8,12,20,40,60)
W={0:'',2:2,3:3,4:4}
P=lambda w:''.join(f'str.w r2,[r11,#{8*i}];' for i in range(w))
for v,h in (('axi','itcm'),('dtcm','axi'),('axi','axi')):
    for w in (0,2,3,4):
        for n in N: C.append(ex.case((v,h,w,n),pre=P(w)+'nop;'*n,vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400;'))
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'h6')
    if 'dry' in sys.argv: a=f
    A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
    d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]; print('exact',sum(x==0 for x in d),'of',len(d),'error',sum(map(abs,d)))
    for r in dict.fromkeys(k[:3] for k in a): print(*r,' '.join(f'{A[r+(n,)][0][0]-n//2:3}{F[r+(n,)][0][0]-A[r+(n,)][0][0] or ".":>3}/{F[r+(n,)][1][0]-A[r+(n,)][1][0] or ".":>2}' for n in N))
