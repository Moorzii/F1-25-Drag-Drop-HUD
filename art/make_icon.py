from PIL import Image, ImageDraw
S=2048; k=S/512
OFF=(-12,24)
def s(*v): return [(x+OFF[i%2])*k for i,x in enumerate(v)]
im=Image.new('RGB',(S,S),(11,12,20)); d=ImageDraw.Draw(im)
# ghost: dashed outline where the panel was
gx0,gy0,gx1,gy1=64,232,316,388
def dash(x0,y0,x1,y1,seg=18,gap=12,w=6,col=(110,118,150)):
    import math
    L=math.hypot(x1-x0,y1-y0); n=int(L//(seg+gap))+1
    for i in range(n):
        a=i*(seg+gap)/L; b=min((i*(seg+gap)+seg)/L,1)
        d.line(s(x0+(x1-x0)*a,y0+(y1-y0)*a,x0+(x1-x0)*b,y0+(y1-y0)*b),fill=col,width=int(w*k))
for (a,b,c,e) in [(gx0,gy0,gx1,gy0),(gx1,gy0,gx1,gy1),(gx1,gy1,gx0,gy1),(gx0,gy1,gx0,gy0)]: dash(a,b,c,e)
# motion trail
# panel (moved up-right), navy->red gradient like Teammate Tracker
px0,py0,px1,py1=176,112,448,282
pan=Image.new('RGB',(S,S)); pd=ImageDraw.Draw(pan)
for y in range(int(py0*k),int(py1*k)):
    t=max(0,(y/k-(py0+60))/(py1-py0-60))
    c=tuple(int(a+(b-a)*t) for a,b in zip((27,32,64),(178,12,46)))
    pd.line([((px0+OFF[0])*k,y+OFF[1]*k),((px1+OFF[0])*k,y+OFF[1]*k)],fill=c)
mask=Image.new('L',(S,S),0); ImageDraw.Draw(mask).rounded_rectangle(s(px0,py0,px1,py1),radius=22*k,fill=255)
im.paste(pan,(0,0),mask); d=ImageDraw.Draw(im)
d.rounded_rectangle(s(px0,py0,px1,py0+44),radius=22*k,fill=(92,99,130))
d.rectangle(s(px0,py0+26,px1,py0+44),fill=(92,99,130))
d.rounded_rectangle(s(px0,py0,px1,py1),radius=22*k,outline=(205,210,228),width=int(5*k))
# simple HUD content bars
d.rounded_rectangle(s(206,190,330,214),radius=10*k,fill=(240,242,248))
d.rounded_rectangle(s(206,228,290,248),radius=9*k,fill=(200,205,222))
d.rounded_rectangle(s(350,186,358,252),radius=3*k,fill=(225,10,40))
d.rounded_rectangle(s(374,196,420,216),radius=9*k,fill=(240,242,248))
# yellow selection corners
Y=(255,210,0); L=34; W=int(9*k); m=12
for (cx,cy,dx,dy) in [(px0-m,py0-m,1,1),(px1+m,py0-m,-1,1),(px0-m,py1+m,1,-1),(px1+m,py1+m,-1,-1)]:
    d.line(s(cx,cy,cx+dx*L,cy),fill=Y,width=W); d.line(s(cx,cy,cx,cy+dy*L),fill=Y,width=W)
# mouse cursor arrow grabbing the panel
tip=(300,232); sc=1.25
pts=[(0,0),(0,150),(36,116),(62,176),(92,163),(66,105),(116,105)]
P=[((tip[0]+OFF[0]+x*sc*0.8)*k,(tip[1]+OFF[1]+y*sc*0.8)*k) for x,y in pts]
d.polygon(P,fill=(11,12,20)); 
P2=[((tip[0]+OFF[0]+x*sc*0.8)*k,(tip[1]+OFF[1]+y*sc*0.8)*k) for x,y in pts]
d.line(P2+[P2[0]],fill=(11,12,20),width=int(22*k),joint='curve')
d.polygon(P,fill=(255,255,255))
d.line(P+[P[0]],fill=(20,22,34),width=int(5*k),joint='curve')
im=im.resize((512,512),Image.LANCZOS); im.save('/home/claude/huddrag/art/icon.png')
im.resize((128,128),Image.LANCZOS).save('/home/claude/huddrag/art/icon_128_preview.png')
