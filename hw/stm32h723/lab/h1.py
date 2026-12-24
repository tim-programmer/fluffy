# SPDX-License-Identifier: Apache-2.0
import ex; C=[]
R=['r0','r0-r1','r0-r2','r0-r3','r0-r3,r5','r0-r3,r5,r7','r0-r3,r5,r7,r9','r0-r3,r5,r7,r9-r10']
A=dict(vt='dtcm')
for sp in ('dtcm','axi'):
    for hat in ('itcm','axi'):
        for w in (0,20,60):
            for i in (0,1,3,7):
                r='{'+R[i]+'}'; b=f'push {r}; {"nop;"*w} pop.w {r};' if i else f'str r0,[sp,#-4]!; {"nop;"*w} ldr r0,[sp],#4;'
                C.append(ex.case((f'{sp} {hat} body push k{w} pop',i+1),hat=hat,sp=sp,hb=b+'ldr.w r4,[r0];',**A))
                C.append(ex.case((f'{sp} {hat} ret  push k{w} pop',i+1),hat=hat,sp=sp,ret=b+'bx lr;',**A))
        for w in (0,8,20,60):
            C.append(ex.case((f'{sp} {hat} push only, k then bx',w),hat=hat,sp=sp,ret='push {r0-r3};'+'nop;'*w+'add sp,#16; bx lr;',**A))
            C.append(ex.case((f'{sp} {hat} load only, k then bx',w),hat=hat,sp=sp,ret='ldr r2,[sp,#-64];'+'nop;'*w+'bx lr;',**A))
            C.append(ex.case((f'{sp} {hat} str far, k then bx',w),hat=hat,sp=sp,ret='str r2,[sp,#-64];'+'nop;'*w+'bx lr;',**A))
            C.append(ex.case((f'{sp} {hat} body: k, ldr far',w),hat=hat,sp=sp,hb='nop;'*w+'ldr r2,[sp,#-64]; ldr.w r4,[r0];',**A))
            C.append(ex.case((f'{sp} {hat} body: k, ldr frame',w),hat=hat,sp=sp,hb='nop;'*w+'ldr r2,[sp,#8]; ldr.w r4,[r0];',**A))
if __name__=='__main__': ex.show(C,'h1')
