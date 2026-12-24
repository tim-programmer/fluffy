# SPDX-License-Identifier: Apache-2.0
# pat.py: patterns of stores, as text. 'A0' STRD to doubleword 0 of line A (lines ascending in memory by letter), 'a0'..'a7' STR of word 0-7 of line A,
# '.' an idle cycle, 'LA4' (n words loaded from word..) not here. Value: when the read of CYCCNT after it issues, less 1 (cycles of the pattern)
from mt import *
import re,random
def toks(p): return re.findall(r'[A-H][0-3]|[a-h][0-7]|\.|\?[a-h][0-7]|&[a-h][0-7][2-8]|!|~|#[a-h][0-3]|%',p)
def body(p):
    o=''
    for t in toks(p):
        if t=='.': o+='nop;nop;'
        elif t=='!': o+='dsb;'
        elif t=='~': o+='str.w r1,[sp,#-8];'
        elif t=='%': o+='ldr.w r1,[r7,#1024];'
        elif t[0]=='#': o+=f'ldrd r1,r2,[r7,#{32*(ord(t[1])-97)+8*int(t[2])}];'
        elif t[0]=='&': o+=f'add.w lr,r7,#{32*(ord(t[1])-97)+4*int(t[2])};ldm.w lr,{regs(int(t[3]))};'
        elif t[0]=='?': o+=f'ldr.w r1,[r7,#{32*(ord(t[1])-97)+4*int(t[2])}];'
        elif t[0].isupper(): o+=f'strd r1,r2,[r7,#{32*(ord(t[0])-65)+8*int(t[1])}];'
        else: o+=f'str.w r1,[r7,#{32*(ord(t[0])-97)+4*int(t[1])}];'
    return o
def pcase(p): return case((p,),body(p),'axi',0)
