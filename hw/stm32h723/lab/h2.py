# SPDX-License-Identifier: Apache-2.0
import ex; C=[]
OPS=[('none',''),('str-4','str r0,[sp,#-4];'),('str-8','str r0,[sp,#-8];'),('str-32','str r0,[sp,#-32];'),('str-64','str r0,[sp,#-64];'),('strd-8','strd r0,r1,[sp,#-8];'),('strd-64','strd r0,r1,[sp,#-64];'),('stm4-16','push {r0-r3}; add sp,#16;'),('stm8-32','push {r0-r3,r5,r7,r9-r10}; add sp,#32;'),('str2','str r0,[sp,#-64]; str r0,[sp,#-96];'),('str-4,ldr','str r0,[sp,#-4]; ldr r2,[sp,#-4];'),('strd-8,ldrd','strd r0,r1,[sp,#-8]; ldrd r0,r1,[sp,#-8];'),('strd-64,ldr far','strd r0,r1,[sp,#-64]; ldr r2,[sp,#-128];'),('str-64,ldr far','str r0,[sp,#-64]; ldr r2,[sp,#-128];'),('str frame','str r0,[sp,#0];'),('dsb','dsb;')]
for sub in (0,8,16,24):
    fo=(-32-sub)%32
    for n,o in OPS:
        for w in (0,6,30): C.append(ex.case((f'f{fo:2} ret {n}',w),hat='itcm',sp='axi',vt='dtcm',sub=sub,ret=o+'nop;'*w+'bx lr;'))
    for i in range(8): C.append(ex.case((f'f{fo:2} body ldr frame word, k0',i),hat='itcm',sp='axi',vt='dtcm',sub=sub,hb=f'ldr r2,[sp,#{4*i}]; ldr.w r4,[r0];'))
    for i in range(8): C.append(ex.case((f'f{fo:2} body ldr frame word, k0 after strd',i),hat='itcm',sp='axi',vt='dtcm',sub=sub,hb=f'strd r0,r1,[sp,#-64]; nop;nop;nop;nop; ldr r2,[sp,#{4*i}]; ldr.w r4,[r0];'))
if __name__=='__main__': ex.show(C,'h2')
