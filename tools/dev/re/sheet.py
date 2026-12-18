import sys,glob,os
from PIL import Image, ImageDraw
d=sys.argv[1]; fs=sorted(glob.glob(os.path.join(d,'*.fb.bmp')))
ims=[Image.open(f).convert('RGB') for f in fs]; w,h=256,224; cols=4; rows=(len(ims)+cols-1)//cols
S=Image.new('RGB',(cols*w,rows*(h+12)),'white'); dr=ImageDraw.Draw(S)
for i,(f,im) in enumerate(zip(fs,ims)):
    x,y=(i%cols)*w,(i//cols)*(h+12); S.paste(im.crop((0,0,w,h)),(x,y+12)); dr.text((x+2,y),os.path.basename(f).split('.')[0],fill='black')
S.save(sys.argv[2])
