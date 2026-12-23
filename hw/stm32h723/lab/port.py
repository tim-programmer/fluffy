# SPDX-License-Identifier: Apache-2.0
from multi import mrun
no=lambda k:'nop;'*k
def T(uid,mem,body):
    return f'push {{r2,r4-r7,r9}}; ldr r9,=0xe0001004; movs r7,#5; mov r3,r6; movw r12,#{mem&0xffff}; movt r12,#{mem>>16}; .balign 8; .{uid}o: nop;nop;nop;nop; ldr r4,[r9]; nop;nop;nop;nop; {body.replace("@","."+uid)}; nop; nop;nop;nop;nop;nop;nop;nop; ldr r5,[r9]; subs r5,r5,r4; str r5,[r8],#4; '+no(24)+f' subs r7,#1; nop;nop;nop;nop;nop;nop; bne.w .{uid}o; pop {{r2,r4-r7,r9}}'
W='nop.w;'
B={}
for n in (4,8,16,32): B[f'w {n}']=W*n
L='ldr.w r2,[r12];'
for m in (1,2,3,4,6,8,12): B[f'(l+7w)x{m}']=(L+W*7)*m
for m in (1,2,3,4,6,8,12): B[f'(l+3w)x{m}']=(L+W*3)*m
for m in (1,2,3,4,6,8,12): B[f'(l+w)x{m}']=(L+W)*m
for m in (1,2,3,4,6,8,12): B[f'(l+3n)x{m}']=(L+'nop;'*3)*m
for m in (1,2,3,4,6,8): B[f'(l04+6w)x{m}']=(L+'ldr.w r2,[r12,#4];'+W*6)*m
for m in (1,2,3,4,6,8): B[f'(l48+6w)x{m}']=('ldr.w r2,[r12,#4];ldr.w r2,[r12,#8];'+W*6)*m
for m in (1,2,3,4,6,8): B[f'(l48+6n)x{m}']=('ldr.w r2,[r12,#4];ldr.w r2,[r12,#8];'+'nop;'*6)*m
for m in (1,2,3,4,6,8): B[f'(w+l48+5n)x{m}']=('nop;ldr.w r2,[r12,#4];ldr.w r2,[r12,#8];'+'nop;'*5)*m
for m in (1,2,3,4,6,8): B[f'(s+7w)x{m}']=('str.w r2,[r12];'+W*7)*m
for m in (1,2,3,4,6,8): B[f'(ldrd+6w)x{m}']=('ldrd r2,r3,[r12];'+W*6)*m
if __name__=='__main__':
  S=[(f'{k}|{h}',T(f'x{i}{h}',a,b),500) for i,(k,b) in enumerate(B.items()) for h,a in (('i',0x9000),('d',0x20001000))]
  c=mrun(S,5); f=mrun(S,5,True)
  G={}
  for k in B:
    for h in 'id': G.setdefault((k.rsplit('x',1)[0] if 'x' in k else 'w',h),[]).append((c[f'{k}|{h}'][4],f[f'{k}|{h}'][4]))
  for g,v in G.items(): print(f'{g[0]:12}{g[1]} chip {[x[0] for x in v]}','' if all(a==b for a,b in v) else f'fluf {[x[1] for x in v]}')
