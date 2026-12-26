# SPDX-License-Identifier: Apache-2.0
"""Pairs, turns and transfers between flash and AXI SRAM, run from ITCM. Used as f1.py; it needs no image. F and A are
loads of flash and AXI SRAM at an offset, h and b those of halfwords and bytes, S a store to AXI SRAM and M4 LDM of four
registers. Each starts after a load of another line of flash and a pause."""
import f1
from f1 import *
FL=0x08000400
PAT='''F0|F0 F4|F0 F12|F0 F20|F4 F8|F0 F36|F4 F32|F0 F12 F16 F28|F0 F36 F64 F100|F0 F36 F0 F36|F0 F12 F32 F44|F0 F4 F32 F36|F28 F32
A0|A0 A4|A0 A12|A0 A36|A4 A32|F0 A0|F0 A4|F4 A0|A0 F0|A0 F4|F0 A0 F8 A8|F0 A4 F8 A12|A0 F0 A8 F8|A0 F4 A8 F12|A0 F4 A8 F36|F0 F8 A0 A8|A0 A8 F0 F8|F0 A0 A8 A16 A24 F8|F0 A0 F32 A0 F64 A0|A0 A8 F0 A0 A8
Fh0|Fh0 Fh2|Fb0 Fb1|Fb0 Fb5|Fb1 Fb36|Fh0 Fh38|Ah0 Ah2|Ab0 Ab5|Ab1 Ab36|Fb1 Fb8 Fb16 Fb24|F2|F6|F30|A2|A30
MF2,0|MF3,0|MF4,0|MF5,0|MF6,0|MF7,0|MF2,4|MF3,4|MF4,4|MF7,4|MF2,20|MF4,20|MF7,20|MF2,24|MF2,28|MF3,28|MF4,28|MF7,28|MF4,0 MF4,16|MF4,0 F16|F16 MF4,0|MF4,0 A0|A0 MF4,0
MA2,0|MA4,0|MA7,0|MA4,20|MA7,20|MA4,28|S0 F0|S0 S4 F0|S0 F0 A32|F0 S0 F8|S0 n4 F0 F8|F0 n1 F8|F0 n2 F8|F0 n3 F8|F0 n1 F36|F0 n3 F36|F0 n1 A0|F0 n3 A0|A0 n1 F0|A0 n3 F0'''.replace('\n','|').split('|')
RG=('r2','r3','r4','r7','r9','r10','r11')
def asm(p):
    o=[]; n=0
    for t in p.split():
        r=RG[n%7]; n+=1
        if t[0]=='n': o+=['nop.w']*(2*int(t[1:]))
        elif t[0]=='M': k,at=t[2:].split(','); o.append(f'ldm.w r{"12" if t[1]=="F" else "14"},{{{",".join(RG[:int(k)])}}}'); o.insert(0,f'@{t[1]}{at}')
        else:
            z=t[1] if t[1] in 'hb' else ''; a=int(t[1+len(z):]); o.append(f'{"str" if t[0]=="S" else "ldr"}{z}.w {r},[{"r6" if t[0]=="F" else "r5"},#{a}]')
    pre=''.join(f'add.w {"r12" if x[1]=="F" else "lr"},{"r6" if x[1]=="F" else "r5"},#{x[2:]}\n' for x in o if x[0]=='@')
    return pre,'\n'.join(x for x in o if x[0]!='@')+'\n'
def cases(acr):
    C=[]
    for d in (0,1):
        for p in dict.fromkeys(PAT):
            pre,b=asm(p)
            # The cache, if on, is off again and empty for each, so that all miss at first.
            one=f'ldr.w r3,[r6,#1024]\ndsb\n'+'nop.w\n'*40+pre+f'.balign 32\ndsb\nisb\nldr r1,[r0]\n{b}ldr r3,[r0]\nsubs r3,r3,r1\nstr r3,[r8],#4\n'
            C.append((f'{"cached" if d else "off"}|{acr:02x}|0{d}|{p}',wrap(f'ldr r6,={FL:#x}\nldr r5,={B:#x}\n'+one*3,3,0,d,acr),1500))
    return C
ACRS=(0x32,0x37)
if __name__=='__main__':
    out=f.OUT+'/f3.pkl'; img=f.OUT+'/f3_flash'
    with open(img+'.bin','wb') as x: x.write(bytes(64))
    if 'board' in sys.argv:
        b=measure([c for a in ACRS for c in cases(a)],'f3')[0]
        with open(out,'wb') as x: pickle.dump(b,x)
    fl={}
    for a in ACRS: fl.update(fluffy(cases(a),'f3',a,img))
    with open(out,'rb') as x: b=pickle.load(x)
    scores(b,fl)
    for d in ('off|32|00','off|37|00','cached|32|01','cached|37|01'):
        print(d,' '.join(f'[{k.split("|")[3]}] {b[k][3 if d[0]=="o" else 2]}{fl[k][3 if d[0]=="o" else 2]-b[k][3 if d[0]=="o" else 2]:+},' for k in fl if k.startswith(d)).replace('+0,',','))
