# Render Mickey's (costume: args TILETABLE MSBASE, e.g. 8bc8 1771) animation frames from ROM (gfx table $00:8822) + WRAM dump (metasprites $7E:2000, CGRAM).
import sys,zlib,struct
rom=open(sys.argv[1],'rb').read(); w=open(sys.argv[2],'rb').read(); cg=open(sys.argv[3],'rb').read(); out=sys.argv[4]
def ra(b,a): return (b&0x7f)*0x8000+(a-0x8000)
def r16(b,a): o=ra(b,a); return rom[o]|rom[o+1]<<8
def w16(a): return w[a]|w[a+1]<<8
pal=[]
for i in range(16):
    c=cg[(128+i)*2]|cg[(128+i)*2+1]<<8; pal.append(((c&31)<<3,(c>>5&31)<<3,(c>>10&31)<<3))
B=int(sys.argv[6],16) if len(sys.argv)>6 else 0; N=w16(0x2000+B)//2; T=int(sys.argv[5],16) if len(sys.argv)>5 else 0x8822
C=48; cols=10; rows=(N+cols-1)//cols
img=bytearray(b'\x30\x30\x40'*(C*cols)*(C*rows))
def put(x,y,c):
    if 0<=x<C*cols and 0<=y<C*rows: img[(y*C*cols+x)*3:(y*C*cols+x)*3+3]=bytes(c)
for f in range(N):
    vram=bytearray(0x40000); p=r16(0,T+f*2); dest=0x6000
    while True:
        src=r16(0,p); bank=rom[ra(0,p+2)]; size=r16(0,p+3); p+=5
        o=ra(bank,src); vram[dest*2:dest*2+size]=rom[o:o+size]
        if rom[ra(0,p)]==0xFF: break
        dest+=r16(0,p); p+=2
    ms=0x2000+B+w16(0x2000+B+f*2); n=w[ms]
    ox=(f%cols)*C+C//2; oy=(f//cols)*C+C-4
    for i in range(n):
        e=ms+1+i*8; px=struct.unpack('<h',w[e:e+2])[0]; py=struct.unpack('<h',w[e+4:e+6])[0]; at=w16(e+6)
        sz=16 if at&0x1000 else 8; t0=at&0x1FF
        for ty in range(sz):
            for tx in range(sz):
                sx=sz-1-tx if at&0x4000 else tx; sy=sz-1-ty if at&0x8000 else ty
                t=t0+(sx>>3)+(sy>>3)*16; a=((0x6000+t*16)&0x7FFF)*2; r_=sy&7; b=7-(sx&7)
                v=sum(((vram[a+off]>>b)&1)<<k for k,off in enumerate((r_*2,r_*2+1,16+r_*2,17+r_*2)))
                if v: put(ox+px+tx,oy+py+ty,pal[v])
    for k in range(3): put(ox,oy+k,(255,255,0))  # anchor
W=C*cols;H=C*rows
raw=b''.join(b'\0'+bytes(img[y*W*3:(y+1)*W*3]) for y in range(H))
def ch(t,d): return struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
open(out,'wb').write(b'\x89PNG\r\n\x1a\n'+ch(b'IHDR',struct.pack('>IIBBBBB',W,H,8,2,0,0,0))+ch(b'IDAT',zlib.compress(raw))+ch(b'IEND',b''))
print(N,'frames')
