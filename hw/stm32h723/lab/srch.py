# SPDX-License-Identifier: Apache-2.0
import os,rf,fit,random,sys,time,pickle
seen={}
def ev(V):
    V=[v for v in dict.fromkeys(V) if v not in seen]
    if not V: return
    R=rf.many(V)[1]; F={r[2]:r[3] for r in fit.many(V)}
    for v in V:
        x={}
        for n,(S,reps,st,ix) in rf.SETS.items():
            x[n]=(sum(rf.C[n][k][ix]!=R[v][n][k][ix] for k in rf.C[n]),sum(rf.C[n][k][0]!=R[v][n][k][0] for k in rf.C[n]))
        g={}
        for n,a in x.items(): g[n[:3]]=g.get(n[:3],0)+a[0]
        g.update({k:z[0] for k,z in F[v].items()})
        seen[v]=(sum(g.values()),g)
if __name__=='__main__':
    T=float(os.environ["T"]); t=time.time(); random.seed(int(os.environ.get("SEED","1")))
    exec(os.environ['INIT'])
    while time.time()-t<T:
        top=sorted(seen,key=lambda v:seen[v][0])[:8]; N=[]
        for v in top:
            for i in range(19):
                for d in ((-1,1) if i not in (1,4,5) else (-3,-2,-1,1,2)):
                    w=list(v); w[i]+=d
                    if min(w)>=0 and w[1]<=15 and w[4]<=15 and w[1]>1 and w[4]>1 and w[5]<=31 and w[11]<=1 and 1<=w[10]<=4 and w[12]<=2 and w[2]<=8 and w[13]<=3 and w[14]<=1: N.append(tuple(w))
        N=[v for v in dict.fromkeys(N) if v not in seen]
        if not N: break
        random.shuffle(N); ev(N[:60])
    for v in sorted(seen,key=lambda v:seen[v][0])[:6]: print(seen[v][0],v,seen[v][1])
    print(len(seen)); pickle.dump(seen,open('srch.pkl','wb'))
