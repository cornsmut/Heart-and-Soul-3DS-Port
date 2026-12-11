#!/usr/bin/env python3
# The CIA's HOME Menu banner: cia/boxart.png on a Game Boy Advance box turned
# to show its spine. Run from 3ds_port/; writes cia/banner.png (256x128).
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageEnhance
art = Image.open('cia/boxart.png').convert('RGBA')
S = 4                      # supersample
W, H = 256*S, 128*S
def coeffs(dst, src):
    # perspective coeffs mapping output(dst) -> input(src)
    A=[];B=[]
    for (x,y),(u,v) in zip(dst,src):
        A.append([x,y,1,0,0,0,-u*x,-u*y]); B.append(u)
        A.append([0,0,0,x,y,1,-v*x,-v*y]); B.append(v)
    return np.linalg.solve(np.array(A,float),np.array(B,float))
def project(p, yaw, pitch, dist, f, cx, cy):
    x,y,z=p
    cyw,syw=np.cos(yaw),np.sin(yaw); x,z=x*cyw+z*syw,-x*syw+z*cyw
    cp,sp=np.cos(pitch),np.sin(pitch); y,z=y*cp-z*sp,y*sp+z*cp
    z+=dist
    return (cx+f*x/z, cy+f*y/z)
def face(canvas, tex, quad, shade=1.0):
    w,h=tex.size
    c=coeffs(quad,[(0,0),(w,0),(w,h),(0,h)])
    t=tex.transform(canvas.size, Image.PERSPECTIVE, tuple(c), Image.BICUBIC)
    m=Image.new('L',canvas.size,0); ImageDraw.Draw(m).polygon(quad,fill=255)
    if shade!=1.0: t=ImageEnhance.Brightness(t).enhance(shade)
    canvas.paste(t,(0,0),m)
# box: front face square 1x1.1 (w x h), depth 0.24
bw,bh,bd=1.0,1.0,0.22
sw=int(art.height*bd/bh)
g=np.linspace(0,1,sw)[None,:,None]
c=(np.array([150,156,168])*(1-g)+np.array([232,235,240])*g)
spine=Image.fromarray(np.repeat(c,art.height,axis=0).astype('uint8')).convert('RGBA')
sd=ImageDraw.Draw(spine); sd.rectangle((0,0,sw-1,int(art.height*0.12)),fill=(70,70,160,255))
top = Image.new('RGBA',(art.width,int(art.width*bd/bw)),(225,228,234,255))
def render(yaw, pitch=0.0):
    bg=Image.new('RGBA',(W,H),(0,0,0,0))
    P=lambda x,y,z: project((x,y,z),yaw,pitch,3.2,H*2.25,W/2,H/2+4*S)
    x0,x1,y0,y1,z0,z1=-bw/2,bw/2,-bh/2,bh/2,-bd/2,bd/2
    front=[P(x0,y0,z0),P(x1,y0,z0),P(x1,y1,z0),P(x0,y1,z0)]
    left=[P(x0,y0,z1),P(x0,y0,z0),P(x0,y1,z0),P(x0,y1,z1)]
    topq=[P(x0,y0,z1),P(x1,y0,z1),P(x1,y0,z0),P(x0,y0,z0)]
    # shadow
    sh=Image.new('L',(W,H),0); d=ImageDraw.Draw(sh)
    fy=max(p[1] for p in front)
    d.ellipse((W/2-60*S,fy-6*S,W/2+60*S,fy+7*S),fill=110)
    sh=sh.filter(ImageFilter.GaussianBlur(5*S))
    bg.paste(Image.new('RGBA',(W,H),(10,20,40,255)),(0,0),sh)
    right=[P(x1,y0,z0),P(x1,y0,z1),P(x1,y1,z1),P(x1,y1,z0)]
    area=lambda q: sum(q[i][0]*q[(i+1)%4][1]-q[(i+1)%4][0]*q[i][1] for i in range(4))
    for q in (left,right):
        if area(q)>0: face(bg,spine,q,0.72)
    face(bg,art,front,1.0)
    return bg.resize((256,128),Image.LANCZOS)
img=render(-0.62)
img.save('cia/banner.png')
big=img.resize((1024,512),Image.NEAREST); 
back=Image.new('RGBA',big.size,(200,205,215,255)); back.alpha_composite(big); back.save('build/cia_banner_preview.png')
