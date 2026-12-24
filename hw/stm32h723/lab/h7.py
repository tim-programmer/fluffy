# SPDX-License-Identifier: Apache-2.0
# lines that were made to go before an SVC, of whole or half doublewords, n NOPs before it: what the first read of a line costs then
import ex,sys,fastrun
sw=lambda *o:''.join(f'str.w r2,[r11,#{x}];' for x in o); sd=lambda *o:''.join(f'strd r2,r3,[r11,#{x}];' for x in o); D='str.w r2,[r7,#4];'
W={'none':'','4w':sw(0,8,16,24),'4w,dt':sw(0,8,16,24)+D,'8w':sw(*range(0,32,4)),'8w,dt':sw(*range(0,32,4))+D,'4d':sd(0,8,16,24),'4w,+':sw(0,8,16,24,32),'8w,+':sw(*range(0,32,4))+sw(32),'4w,dt,w':sw(0,8,16,24)+D+'nop;'*8+sw(28),'dt':D,'1w':sw(0)}
N=(0,1,2,4,6,8,10,12,16,20,24,30,40,60); C=[]
for v,h in (('axi','itcm'),('dtcm','axi'),('axi','axi')):
    for w in W:
        for n in N: C.append(ex.case((v,h,w,n),pre=W[w]+'nop;'*n,vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400; ldr.w r7,=0x2000a800;'))
if __name__=='__main__':
    a,f=fastrun.measure(C,10,'h7')
    if 'dry' in sys.argv: a=f
    A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
    d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]; print('exact',sum(x==0 for x in d),'of',len(d),'error',sum(map(abs,d)))
    for r in dict.fromkeys(k[:3] for k in a): print(f'{r[0]:4} {r[1]:4} {r[2]:8}',' '.join(f'{A[r+(n,)][0][0]-A[r[0],r[1],"none",n][0][0]:3}{F[r+(n,)][0][0]-A[r+(n,)][0][0] or ".":>3}/{F[r+(n,)][1][0]-A[r+(n,)][1][0] or ".":>2}' for n in N))
