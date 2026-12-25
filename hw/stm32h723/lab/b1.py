# SPDX-License-Identifier: Apache-2.0
# Short loops from the first time they run: N passes, p NOPs before SUBS, k between it and the branch, o NOPs before the loop. All six runs of each count
import fastrun,sys
P=6
def wrap(key,body,n,sep=''):
    n0=wrap.n=getattr(wrap,'n',0)+1; u=f'b{n0}'
    # r12 counts the runs. Its branch is far from the loop's
    return (key,f'''push {{r4-r7,lr}}; mov.w r12,#{P}; b.w .L{u}
.balign 32
.L{u}: {sep} b.w .M{u}
.balign 32
.M{u}: ldr r1,[r0]; {body.replace('@@',u)} ldr r3,[r0]; subs r3,r3,r1; str r3,[r8],#4; {'nop;'*24} subs.w r12,r12,#1; bne.w .L{u}; pop {{r4-r7,lr}}''',n+260)
def loop(N,p,k,o,br='bne.n'): return f'movs r7,#{N};'+'nop;'*o+'lp_@@:'+'nop;'*p+'subs r7,#1;'+'nop;'*k+f'br_@@: {br} lp_@@;'
K=[(N,p,k,o) for N in (1,2,3,4,5) for p in (0,1,2,3,4,6,8,10,12,16,20) for k in (0,1,4) for o in (0,2)]
if __name__=='__main__':
    C=[wrap((*q,s),loop(*q),60+2*sum(q),'dsb; isb;' if s else '') for q in K for s in (0,1)]
    a,f=fastrun.measure(C,P,'b1')
    for r in range(P): print('run',r+1,'exact',sum(a[c][r]==f[c][r] for c in a),'of',len(a),'error',sum(abs(a[c][r]-f[c][r]) for c in a))
    for c in a:
        if c[4]==0 and c[3]==0 and (c[2]==0 or 'v' in sys.argv): print(c[:3],*a[c],'|',*f[c],'' if a[c]==f[c] else '   *')
