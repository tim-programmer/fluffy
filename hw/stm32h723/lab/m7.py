# SPDX-License-Identifier: Apache-2.0
# FP transfers: alone, in rows, with a user of the result, and among integer instructions
from mt import *
C=[]
for mem in ('dtcm','axi'):
    X={'vldr s':'vldr s0,[r7];','vldr d':'vldr d0,[r7];','vldr s x2':'vldr s0,[r7];vldr s1,[r7,#4];','vldr s x3':'vldr s0,[r7];vldr s1,[r7,#4];vldr s2,[r7,#8];','vldr d x2':'vldr d0,[r7];vldr d1,[r7,#8];','vldr d x3':'vldr d0,[r7];vldr d1,[r7,#8];vldr d2,[r7,#16];',
     'vstr s x2':'vstr s0,[r7];vstr s1,[r7,#4];','vstr s x3':'vstr s0,[r7];vstr s1,[r7,#4];vstr s2,[r7,#8];','vstr d x2':'vstr d0,[r7];vstr d1,[r7,#8];','vstr d x3':'vstr d0,[r7];vstr d1,[r7,#8];vstr d2,[r7,#16];',
     'vldm d1':'vldm r7,{d0};','vldm d2':'vldm r7,{d0-d1};','vldm d3':'vldm r7,{d0-d2};','vldm d4':'vldm r7,{d0-d3};','vldm d8':'vldm r7,{d0-d7};','vstm d1':'vstm r7,{d0};','vstm d2':'vstm r7,{d0-d1};','vstm d3':'vstm r7,{d0-d2};','vstm d4':'vstm r7,{d0-d3};','vstm d8':'vstm r7,{d0-d7};',
     'vldm s2':'vldm r7,{s0-s1};','vldm s1-2':'vldm r7,{s1-s2};','vldm s6':'vldm r7,{s0-s5};','vldm s5':'vldm r7,{s0-s4};','vldm s7':'vldm r7,{s0-s6};','vstm s6':'vstm r7,{s0-s5};','vstm s5':'vstm r7,{s0-s4};','vstm s1-2':'vstm r7,{s1-s2};',
     'nop vldr s':'nop;vldr s0,[r7];','vldr s nop':'vldr s0,[r7];nop;','vldr s nop2':'vldr s0,[r7];nop;nop;','add vldr s':'adds r1,#1;vldr s0,[r7];','vldr s add':'vldr s0,[r7];adds r1,#1;','vldr s 3add':'vldr s0,[r7];adds r1,#1;adds r1,#1;adds r1,#1;','vstr s 3add':'vstr s0,[r7];adds r1,#1;adds r1,#1;adds r1,#1;','vldr d 3add':'vldr d0,[r7];adds r1,#1;adds r1,#1;adds r1,#1;',
     'vadd':'vadd.f32 s4,s4,s5;','vadd x2':'vadd.f32 s4,s4,s5;vadd.f32 s4,s4,s5;','vldr vadd':'vldr s0,[r7];vadd.f32 s4,s0,s5;','vldr vadd ind':'vldr s0,[r7];vadd.f32 s4,s4,s5;','vldr nop4 vadd':'vldr s0,[r7];nop;nop;nop;nop;vadd.f32 s4,s0,s5;','vldm4 vadd last':'vldm r7,{s0-s3};vadd.f32 s4,s3,s5;','vldm4 vadd first':'vldm r7,{s0-s3};vadd.f32 s4,s0,s5;','vadd vstr':'vadd.f32 s4,s4,s5;vstr s4,[r7];','vldr vmov':'vldr s0,[r7];vmov r1,s0;','vldr vstr':'vldr s0,[r7];vstr s0,[r7,#8];','vldrd vaddd':'vldr d0,[r7];vadd.f64 d3,d0,d4;','ldr vldr':'ldr.w r1,[r7];vldr s0,[r7,#4];','vldr ldr':'vldr s0,[r7];ldr.w r1,[r7,#4];','str vstr':'str.w r1,[r7];vstr s0,[r7,#4];','vldmia! x2':'mov lr,r7;vldmia lr!,{s0-s3};vldmia lr!,{s4-s7};','vstmia! x2':'mov lr,r7;vstmia lr!,{s0-s3};vstmia lr!,{s4-s7};'}
    for n,b in X.items():
        for off in (0,4,20,24): C.append(case((f'{mem} {n}',off),b,mem,off))
    for n,l in (('s16-19','{s16-s19}'),('d8-9','{d8-d9}'),('d8','{d8}'),('d8-15','{d8-d15}'),('s16-31','{s16-s31}')):
        for k in (0,1,2,4,8,16,40): C.append(case((f'{mem} vpush {n} k vpop',k),f'vpush {l};{"nop;"*k}vpop {l};',mem,0,sp=True))
        for m in (1,2,3,4,5,6): C.append(case((f'{mem} vpush {n} xm',m),f'vpush {l};'*m,mem,0,sp=True))
a,f=measure(C,'m7'); rows(a,f)
