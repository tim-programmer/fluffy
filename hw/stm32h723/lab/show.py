# SPDX-License-Identifier: Apache-2.0
import rf,os
v=tuple(int(x) for x in os.environ['V'].split(','))
if __name__=='__main__':
    R=rf.many([v])[1][v]
    for n in rf.SETS:
        if os.environ.get('ONLY','') not in n: continue
        ix=rf.SETS[n][3]
        for k in rf.C[n]:
            a,b=rf.C[n][k],R[n][k]
            if a[ix]!=b[ix]: print(n,f'{k:22}',a,b,a[ix]-b[ix])
