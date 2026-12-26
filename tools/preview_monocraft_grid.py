from pathlib import Path
import re,struct,zlib
s=Path('main/font_monocraft_grid.h').read_text()
glyph=[list(map(int,r.split(','))) for r in re.findall(r'\{([\d,]+)\}',s)]
assert len(glyph)==95 and all(len(g)==10 for g in glyph)
assert sum(x.bit_count() for x in glyph[ord('i')-32][1:2])==1
out=Path('../../outputs/tamanest-116-cores/monocraft-grid')
def png(name,w,h,p):
 def chunk(t,b): return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b)&0xffffffff)
 raw=b''.join(b'\0'+p[y*w*3:(y+1)*w*3] for y in range(h))
 (out/name).write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
bg=(239,237,231); sel=(173,198,180); fg=(24,37,31)
palette=[(34,85,155),(153,52,57),(35,112,73),(117,60,151),(157,78,16),(16,107,128)]
p=bytearray()
def rect(x,y,w,h,c):
 for j in range(y,min(y+h,128)):
  p[(j*128+x)*3:(j*128+x+w)*3]=bytes(c)*w
def text(t,x,y,scale=1,color=fg):
 for ch in t:
  for yy,b in enumerate(glyph[ord(ch)-32]):
   for xx in range(6):
    if b>>xx&1:
     for sy in range(scale):
      for sx in range(scale):
       X=x+xx*scale+sx;Y=y+yy*scale+sy
       if 0<=X<128 and 0<=Y<128:
        i=(Y*128+X)*3;p[i:i+3]=bytes(color)
  x+=6*scale
def right_text(t,right,y,scale,color):
 # Align the last visible pixel, including the font's internal side bearing.
 edge=max(i*6+k+1 for i,ch in enumerate(t) for row in glyph[ord(ch)-32] for k in range(6) if row>>k&1)
 text(t,right-edge*scale,y,scale,color)
def scene(debug=False):
 global p
 p=bytearray(bytes(bg)*128*128)
 rect(0,0,128,28,(215,224,215))
 text('Settings',4,4,2,palette[0] if debug else fg)
 for i,t in enumerate(['Display','Sound','Roms','Device','Shell']):
  y=28+20*i
  if i==4:rect(0,y,128,20,sel)
  if debug:
   c=palette[i+1]
   rect(0,y,128,1,c);rect(0,y+19,128,1,c)
   rect(0,y,1,20,c);rect(127,y,1,20,c)
  text(t,4,y,2,palette[i+1] if debug else fg)
  if t=='Sound':
   right_text('35%',124,y+8,1,palette[1] if debug else fg)
  else:
   right_text('>',124,y,2,palette[0] if debug else fg)
 return p
scene()
png('Monocraft-128.png',128,128,p)
for scale in (2,3):
 size=128*scale
 for grid in (False,True):
  q=bytearray()
  for y in range(size):
   for x in range(size):
    i=((y//scale)*128+x//scale)*3
    rgb=p[i:i+3]
    if grid and (x%scale==0 or y%scale==0) and tuple(rgb)!=fg:
     rgb=bytes(v*85//100 for v in rgb)
    q.extend(rgb)
  png(f'Monocraft-{size}{"-grid" if grid else ""}.png',size,size,q)

scene(True)
png('Monocraft-colour-128.png',128,128,p)
for scale in (2,3):
 size=128*scale
 q=bytearray()
 for y in range(size):
  for x in range(size):
   i=((y//scale)*128+x//scale)*3
   q.extend(p[i:i+3])
 png(f'Monocraft-colour-{size}.png',size,size,q)
