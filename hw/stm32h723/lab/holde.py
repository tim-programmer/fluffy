# SPDX-License-Identifier: Apache-2.0
# held out: random stores to AXI SRAM and to DTCM with a base inside it (r7) or at its end (r9), then an SVC with SP inside DTCM or at its end. Measured after the rules were chosen
import ex,sys,fastrun,random
R=random.Random(999002); C=[]; PL=(('axi','itcm'),('dtcm','axi'),('axi','axi'),('dtcm','itcm'))
def mk():
    o=[]
    for _ in range(R.randint(4,12)):
        k=R.random(); off=4*R.randint(0,15)
        if k<.30: o.append(f'str.w r2,[r11,#{off}]')
        elif k<.42: o.append(f'strd r2,r3,[r11,#{off&~7}]')
        elif k<.52: o.append(f'str.w r2,[r7,#{off}]')
        elif k<.58: o.append(f'strd r2,r3,[r7,#{off&~7}]')
        elif k<.65: o.append(f'str.w r2,[r9,#-{off+128}]')
        elif k<.75: o.append(f'strd r2,r3,[r9,#-{(off&~7)+128}]')
        elif k<.80: o.append(f'ldr.w r3,[r11,#{off}]')
        elif k<.88: o+=['adds r3,#1']*R.randint(1,5)
        else: o+=['nop']*R.randint(1,20)
    return ';'.join(o)+';'
def case(i):
    v,h=PL[i%4]; end=i//4%2
    k,t,n=ex.case((v,h,'end' if end else 'in',i),pre=mk(),vt=v,hat=h,sp='dtcm',setup='ldr.w r11,=0x2401d400; ldr.w r7,=0x2000a800; ldr.w r9,=0x20020000;')
    cp=lambda a,b,l: f'ldr r3,={a:#x}; ldr r5,={b:#x}; mov.w r2,#512; {l}{i}: ldr r1,[r3],#4; str r1,[r5],#4; subs r2,#4; bne {l}{i};'
    a='mov r10,sp;'; assert t.count(a)==1; t=t.replace(a,a+cp(0x2001fe00,0x20006000,'.Lsa'))
    a='mov sp,r10;'; assert t.count(a)==1; t=t.replace(a,cp(0x20006000,0x2001fe00,'.Lsb')+a)
    if end:
        a=f'={ex.SP["dtcm"]};'; assert t.count(a)==1; t=t.replace(a,'=0x20020000;')
    return k,t,n+350
C=[case(i) for i in range(240)]
a,f=fastrun.measure(C,10,'holde')
if 'dry' in sys.argv: a=f
A={k:ex.er(a[k]) for k in a}; F={k:ex.er(f[k]) for k in a}
for e in ('in','end',None):
    d=[F[k][i][0]-A[k][i][0] for k in a if e in (None,k[2]) for i in (0,1)]
    print(e or 'all','exact',sum(x==0 for x in d),'within 1',sum(abs(x)<2 for x in d),'error',sum(map(abs,d)),'worst',max(d,key=abs),'of',len(d))
