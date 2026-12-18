import sys
import os
ROM=open(os.environ.get("MQ_ROM", os.path.join(os.path.dirname(__file__), "../../../Magical Quest Starring Mickey Mouse, The (USA) (Rev 1)/Magical Quest Starring Mickey Mouse, The (USA) (Rev 1).sfc")),"rb").read()
def off(bank,pc): return (bank&0x7f)*0x8000+(pc-0x8000)
# mnemonic, mode
M="""BRK s|ORA dxi|COP s|ORA sr|TSB d|ORA d|ASL d|ORA dil|PHP i|ORA #m|ASL A|PHD i|TSB a|ORA a|ASL a|ORA al
BPL r|ORA diy|ORA di|ORA sriy|TRB d|ORA dx|ASL dx|ORA dily|CLC i|ORA ay|INC A|TCS i|TRB a|ORA ax|ASL ax|ORA alx
JSR a|AND dxi|JSL al|AND sr|BIT d|AND d|ROL d|AND dil|PLP i|AND #m|ROL A|PLD i|BIT a|AND a|ROL a|AND al
BMI r|AND diy|AND di|AND sriy|BIT dx|AND dx|ROL dx|AND dily|SEC i|AND ay|DEC A|TSC i|BIT ax|AND ax|ROL ax|AND alx
RTI i|EOR dxi|WDM #1|EOR sr|MVP mv|EOR d|LSR d|EOR dil|PHA i|EOR #m|LSR A|PHK i|JMP a|EOR a|LSR a|EOR al
BVC r|EOR diy|EOR di|EOR sriy|MVN mv|EOR dx|LSR dx|EOR dily|CLI i|EOR ay|PHY i|TCD i|JML al|EOR ax|LSR ax|EOR alx
RTS i|ADC dxi|PER rl|ADC sr|STZ d|ADC d|ROR d|ADC dil|PLA i|ADC #m|ROR A|RTL i|JMP ai|ADC a|ROR a|ADC al
BVS r|ADC diy|ADC di|ADC sriy|STZ dx|ADC dx|ROR dx|ADC dily|SEI i|ADC ay|PLY i|TDC i|JMP axi|ADC ax|ROR ax|ADC alx
BRA r|STA dxi|BRL rl|STA sr|STY d|STA d|STX d|STA dil|DEY i|BIT #m|TXA i|PHB i|STY a|STA a|STX a|STA al
BCC r|STA diy|STA di|STA sriy|STY dx|STA dx|STX dy|STA dily|TYA i|STA ay|TXS i|TXY i|STZ a|STA ax|STZ ax|STA alx
LDY #x|LDA dxi|LDX #x|LDA sr|LDY d|LDA d|LDX d|LDA dil|TAY i|LDA #m|TAX i|PLB i|LDY a|LDA a|LDX a|LDA al
BCS r|LDA diy|LDA di|LDA sriy|LDY dx|LDA dx|LDX dy|LDA dily|CLV i|LDA ay|TSX i|TYX i|LDY ax|LDA ax|LDX ay|LDA alx
CPY #x|CMP dxi|REP #1|CMP sr|CPY d|CMP d|DEC d|CMP dil|INY i|CMP #m|DEX i|WAI i|CPY a|CMP a|DEC a|CMP al
BNE r|CMP diy|CMP di|CMP sriy|PEI d|CMP dx|DEC dx|CMP dily|CLD i|CMP ay|PHX i|STP i|JML ail|CMP ax|DEC ax|CMP alx
CPX #x|SBC dxi|SEP #1|SBC sr|CPX d|SBC d|INC d|SBC dil|INX i|SBC #m|NOP i|XBA i|CPX a|SBC a|INC a|SBC al
BEQ r|SBC diy|SBC di|SBC sriy|PEA a|SBC dx|INC dx|SBC dily|SED i|SBC ay|PLX i|XCE i|JSR axi|SBC ax|INC ax|SBC alx"""
T=[x.split() for line in M.split('\n') for x in line.split('|')]
SZ={'s':2,'dxi':2,'sr':2,'d':2,'dil':2,'i':1,'#1':2,'A':1,'a':3,'al':4,'r':2,'diy':2,'di':2,'sriy':2,'dx':2,'dily':2,'ay':3,'ax':3,'alx':4,'mv':3,'rl':3,'ai':3,'axi':3,'dy':2,'ail':3}
FMT={'s':'#${:02X}','dxi':'(${:02X},X)','sr':'${:02X},S','d':'${:02X}','dil':'[${:02X}]','#1':'#${:02X}','a':'${:04X}','al':'${:06X}','diy':'(${:02X}),Y','di':'(${:02X})','sriy':'(${:02X},S),Y','dx':'${:02X},X','dily':'[${:02X}],Y','ay':'${:04X},Y','ax':'${:04X},X','alx':'${:06X},X','ai':'(${:04X})','axi':'(${:04X},X)','dy':'${:02X},Y','ail':'[${:04X}]'}
def dis(bank,pc,n,m=1,x=1,stop=False):
    out=[]
    for _ in range(n):
        o=off(bank,pc); op=ROM[o]; mn,md=T[op]
        if md=='#m': sz=2 if m else 3
        elif md=='#x': sz=2 if x else 3
        else: sz=SZ[md]
        b=ROM[o+1:o+sz]; v=int.from_bytes(b,'little') if b else 0
        if md in('#m','#x'): s=f'#${v:0{2*(sz-1)}X}'
        elif md=='r': t=(pc+2+(v-256 if v>127 else v))&0xffff; s=f'${t:04X}'
        elif md=='rl': t=(pc+3+(v-65536 if v>32767 else v))&0xffff; s=f'${t:04X}'
        elif md=='mv': s=f'${b[1]:02X},${b[0]:02X}'
        elif md in('i','A'): s='' if md=='i' else 'A'
        else: s=FMT[md].format(v)
        if mn=='REP': m=0 if v&0x20 else m; x=0 if v&0x10 else x
        if mn=='SEP': m=1 if v&0x20 else m; x=1 if v&0x10 else x
        out.append(f'{bank:02X}:{pc:04X}  {ROM[o:o+sz].hex():10} {mn} {s}   [m{m}x{x}]')
        pc=(pc+sz)&0xffff
        if stop and mn in('RTS','RTL','RTI','JMP','JML','BRA','BRL'): break
    return '\n'.join(out)
if __name__=='__main__':
    a=sys.argv[1]; bank=int(a[:2],16); pc=int(a[3:],16)
    print(dis(bank,pc,int(sys.argv[2]),int(sys.argv[3]) if len(sys.argv)>3 else 1,int(sys.argv[4]) if len(sys.argv)>4 else 1))
