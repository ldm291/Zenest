from pathlib import Path
import re,struct,zlib,html
root=Path(__file__).resolve().parents[1]
out=root.parents[1]/'outputs/tamanest-116-cores/game-picker-review'
out.mkdir(parents=True,exist_ok=True)
glyph=[list(map(int,r.split(','))) for r in re.findall(r'\{([\d,]+)\}',(root/'main/font_monocraft_grid.h').read_text())]
bg=(180,230,204); band=(156,212,184); ink=(18,52,38)
def png(path,p):
 def chunk(t,b):return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b)&0xffffffff)
 raw=b''.join(b'\0'+p[y*1440:(y+1)*1440] for y in range(480))
 path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',480,480,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
def scene(title,rows):
 p=bytearray(bytes(bg)*480*480)
 def rect(x,y,w,h,c):
  for yy in range(max(0,y),min(480,y+h)):
   a=max(0,x);b=min(480,x+w)
   if b>a:p[(yy*480+a)*3:(yy*480+b)*3]=bytes(c)*(b-a)
 def txt(t,x,y,k):
  for ch in t:
   if not 32<=ord(ch)<=126:ch='?'
   for r,bits in enumerate(glyph[ord(ch)-32]):
    for b in range(6):
     if bits>>b&1:rect(x+b*k,y+r*k,k,k,ink)
   x+=6*k
 rect(0,48,480,64,band);txt(title,16,60,2)
 for i,(name,status,age,year) in enumerate(rows[:3]):
  y=112+i*108
  if i==0:rect(0,y,480,108,band)
  # illustrative egg thumbnail, aligned on the menu pixel grid
  for yy,w in enumerate([3,5,7,9,11,11,11,11,9,7,5]):
   x=32-w*2
   rect(x,y+16+yy*4,w*4,4,ink)
   if w>2:rect(x+4,y+16+yy*4,(w-2)*4,4,((242,190,103) if i==0 else (132,179,167)))
  txt(name,64,y+3,2)
  txt(status,64,y+36,2)
  txt(age,64,y+69,2)
  txt(year,412,y+69,2)
 return p
scenes={
 'Color': [('On Fairy','Last played','Age 0 - Gen 1','2019'),('On Magic','Not played yet','',''),('Wondergarden','Played before','Age 0 - Gen 1','2020')],
 'Game families':[('Paradise','7 variants','','2025'),('Pix','2 variants','','2021'),('Smart','2 variants','','2021')],
 'Paradise':[('Glacier','Played before','Age 0 - Gen 1','2025'),('Jade Forest','Not played yet','','2025'),('Land','Not played yet','','2025'),('Sky','Not played yet','','2025')],
}
for i,(title,rows) in enumerate(scenes.items()):png(out/f'game-{i+1}.png',scene(title,rows))
(out/'index.html').write_text('''<!doctype html><meta charset="utf-8"><title>TamaNest game picker</title><style>body{background:#202522;color:#eef4ef;font:16px system-ui;margin:24px}main{display:flex;gap:20px;flex-wrap:wrap}figure{margin:0;padding:12px;background:#303832;border-radius:12px}img{width:min(480px,85vw);image-rendering:pixelated}figcaption{padding:8px}</style><h1>Game picker</h1><p>Preview minh họa với dữ liệu và hình trứng mẫu.</p><main>'''+''.join(f'<figure><img src="game-{i+1}.png"><figcaption>{html.escape(t)}</figcaption></figure>' for i,t in enumerate(scenes))+'</main>')
print(out)
