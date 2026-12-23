# SPDX-License-Identifier: Apache-2.0
"""Real-address sections, chip against parameter sets of a Fluffy binary."""
import lab,rts,clp,itp,tail,chain4,sect5,sect6,ret4,chain,chain2,pickle,shutil,os,sys,subprocess,struct,time
import multiprocessing
Pool=multiprocessing.get_context('fork').Pool
L=lab.L; S0=os.environ.get('OUT','.')
SETS={}
for n,S in (('crc',sect5.S),('mat',sect6.S)):
    for i in range(0,len(S),20): SETS[f'{n}{i//20}']=([(x[0],x[1]) for x in S[i:i+20]],4,4,2)
SETS['itp0']=(itp.S[:80],3,3,2)
SETS['itp1']=(itp.S[80:],3,3,2)
SETS['rts0']=([x for x in rts.S if not x[0].startswith('ldr')][:70],5,5,2)
SETS['rts1']=([x for x in rts.S if not x[0].startswith('ldr')][70:],5,5,2)
SETS['clp0']=([x for x in clp.S if '|w|' in x[0]],4,4,2)
SETS['tail']=(tail.S,4,4,2)
for n,S in (('ret',ret4.S),('c1h',chain.S),('c2h',chain2.S),('c4h',[x for x in chain4.S if x[0].startswith('pvt')])): SETS[n]=([(x[0],x[1]) for x in S],1,6,4)
def prep():
    C={}
    for n,(S,reps,st,ix) in SETS.items():
        lab.build(S,reps); shutil.copy(L+'/lab.elf',f'{L}/rf_{n}.elf'); w=struct.unpack('<4096I',lab.board())
        assert w[0]==0x4d37524d and not w[1]&0x30000
        C[n]={s[0]:w[4+i*st:4+i*st+min(st,5)] for i,s in enumerate(S)}
    pickle.dump(C,open('rf.pkl','wb'))
if not os.path.exists('rf.pkl') : prep()
C=pickle.load(open('rf.pkl','rb'))
def one(a):
    n,v,slot,FL=a; S,reps,st,ix=SETS[n]; port=5000+slot; out=f'{L}/rf_{slot}.bin'
    if os.path.exists(out): os.remove(out)
    p=subprocess.Popen([FL,'run','--board',L+'/board.toml','--gdb',str(port),'--max-cycles','30000000',f'{L}/rf_{n}.elf'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,env={**os.environ,'M7FIT':','.join(map(str,v))})
    try:
        for _ in range(3):
            time.sleep(.15)
            subprocess.run(['arm-none-eabi-gdb','-nx','-batch',f'{L}/rf_{n}.elf','-ex',f'target remote localhost:{port}','-ex','hbreak *batch_done','-ex','continue','-ex',f'dump binary memory {out} 0x24018000 0x2401c000'],capture_output=True,timeout=60)
            if os.path.exists(out): break
    finally: p.kill(); p.wait()
    w=struct.unpack('<4096I',open(out,'rb').read())
    return n,v,{s[0]:w[4+i*st:4+i*st+min(st,5)] for i,s in enumerate(S)}
def many(V,FL=S0+'/fluffy_fit'):
    J=[(n,v,i,FL) for i,(v,n) in enumerate((v,n) for v in V for n in SETS)]
    R={}
    with Pool(12) as p:
        for n,v,r in p.imap_unordered(one,J,1): R.setdefault(v,{})[n]=r
    out=[]
    for v in V:
        q={}
        for n,(S,reps,st,ix) in SETS.items():
            g=n[:3]
            k=[C[n][x][ix]-R[v][n][x][ix] for x in C[n]]; f=[C[n][x][0]-R[v][n][x][0] for x in C[n]]
            a=q.setdefault(g,[0,0,0]); a[0]+=sum(x!=0 for x in k); a[1]+=sum(map(abs,k)); a[2]+=sum(x!=0 for x in f)
        out.append((sum(a[0] for a in q.values()),v,q))
    return sorted(out,key=lambda x:x[0]),R
