# SPDX-License-Identifier: Apache-2.0
# held out: random stores to AXI SRAM and DTCM, loads and reads of the cycle counter, then an SVC. Measured after the rules were chosen
import ex,sys,fastrun,random
R=random.Random(888002); C=[]; PL=(('axi','itcm'),('dtcm','axi'),('axi','axi'),('dtcm','itcm'))
def mk():
    o=[]
    for _ in range(R.randint(3,11)):
        k=R.random(); off=4*R.randint(0,15)
        if k<.30: o.append(f'str.w r2,[r11,#{off}]')
        elif k<.45: o.append(f'strd r2,r3,[r11,#{off&~7}]')
        elif k<.60: o.append(f'str.w r2,[r7,#{off}]')
        elif k<.68: o.append(f'ldr.w r3,[r11,#{off}]')
        elif k<.78: o.append('ldr.w r3,[r0]')
        else: o+=['nop']*R.randint(1,24)
    return ';'.join(o)+';'
for i in range(300):
    v,h=PL[i%4]; C.append(ex.case((v,h,i),pre=mk(),vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400; ldr.w r7,=0x2000a800;'))
a,f=fastrun.measure(C,10,'holdx')
if 'dry' in sys.argv: a=f
A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
d=[F[k][i][0]-A[k][i][0] for k in a for i in (0,1)]
print('exact',d.count(0),'within 1',sum(abs(x)<2 for x in d),'error',sum(map(abs,d)),'worst',max(d,key=abs),'of',len(d))
