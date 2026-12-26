from pathlib import Path
import struct,zlib
root=Path(__file__).resolve().parents[1]
out=root.parents[1]/'outputs/tamanest-116-cores/game-picker-review'
data=(out/'game-1.png').read_bytes()
pos=8; compressed=b''
while pos<len(data):
 n=struct.unpack('>I',data[pos:pos+4])[0]; typ=data[pos+4:pos+8]; body=data[pos+8:pos+8+n];pos+=12+n
 if typ==b'IHDR':w,h,depth,col,_,_,_=struct.unpack('>IIBBBBB',body)
 if typ==b'IDAT':compressed+=body
assert (w,h,depth,col)==(480,480,8,2)
raw=zlib.decompress(compressed)
assert all(raw[y*(w*3+1)]==0 for y in range(h))
def pixel(x,y):
 i=y*(w*3+1)+1+x*3
 return raw[i:i+3]
import re
glyph=[list(map(int,r.split(','))) for r in re.findall(r'\{([\d,]+)\}',(root/'main/font_monocraft_grid.h').read_text())]
bg=bytes((180,230,204));band=bytes((156,212,184));ink=bytes((18,52,38))
small=[[bg for x in range(128)] for y in range(128)]
def rect(x,y,w,h,c):
 for yy in range(max(0,y),min(128,y+h)):
  for xx in range(max(0,x),min(128,x+w)):small[yy][xx]=c
def txt(t,x,y,scale):
 for ch in t:
  if not 32<=ord(ch)<=126:ch='?'
  for r,bits in enumerate(glyph[ord(ch)-32]):
   for b in range(6):
    if bits>>b&1:rect(x+b*scale,y+r*scale,scale,scale,ink)
  x+=6*scale
rect(0,12,128,12,band)
txt('Color',4,14,1)
for i,(name,status,age,year) in enumerate([
 ('On Fairy','Last played','Age 0 - Gen 1','2019'),
 ('On Magic','Not played yet','',''),
 ('Wondergarden','Played before','Age 0 - Gen 1','2020')]):
 y=24+i*34
 if i==0:rect(0,y,128,34,band)
 for dy,width in enumerate([1,3,5,7,7,7,7,5,3]):
  rect(8-width//2,y+12+dy,width,1,ink)
  if width>2:rect(9-width//2,y+12+dy,width-2,1,bytes((242,190,103)) if i==0 else bytes((132,179,167)))
 scale=1
 txt(name,16,y+1,scale)
 txt(status,16,y+12,1)
 txt(age,16,y+23,1)
 txt(year,102,y+23,1)
def save(path,w,h,rows):
 def chunk(t,b):return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b)&0xffffffff)
 path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b''.join(b'\0'+r for r in rows)))+chunk(b'IEND',b''))
save(out/'game-128.png',128,128,[b''.join(r) for r in small])
rows=[]
for y in range(512):
 row=bytearray()
 for x in range(512):
  c=small[y//4][x//4]
  if x%4==0 or y%4==0: c=bytes(v*85//100 for v in c)
  row.extend(c)
 rows.append(bytes(row))
save(out/'game-128-grid.png',512,512,rows)
