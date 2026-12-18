import sys
rom=open(sys.argv[1],'rb').read()
lo,hi=int(sys.argv[2],16),int(sys.argv[3],16)
# opcodes with 16-bit absolute operand (read-ish)
ops={0xAD:'LDA',0xAE:'LDX',0xAC:'LDY',0x2D:'AND',0x0D:'ORA',0x4D:'EOR',0x2C:'BIT',0xBD:'LDA,X',0xB9:'LDA,Y',0xCD:'CMP',0x8D:'STA',0x9C:'STZ',0x8E:'STX',0x8C:'STY',0x3D:'AND,X',0x39:'AND,Y',0x1C:'TRB',0x0C:'TSB'}
from collections import Counter
for i in range(len(rom)-2):
    if rom[i] in ops:
        a=rom[i+1]|rom[i+2]<<8
        if lo<=a<=hi:
            bank=i//0x8000; pc=0x8000+(i%0x8000)
            print(f"{bank:02X}:{pc:04X} {ops[rom[i]]:6} ${a:04X}  ctx={rom[i-3:i+6].hex()}")
