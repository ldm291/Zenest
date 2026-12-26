import re,zlib,struct,pathlib
P=pathlib.Path
def read(f):
 s=P(f).read_text()
 m=[tuple(map(int,x)) for x in re.findall(r'\{(\d+),(\d+)\}',s.split('};')[0].split('=')[1])]
 d=bytes(map(int,re.search(r'mono_data\[\]=\{([^}]+)',s)[1].split(',')))
 return m,d
meta,data=read('/tmp/mc-1.h')
data=bytes(((3 if b>>6 >= 2 else 0)<<6)|(b&63) for b in data)
p=P('main/font_nunito.h')
old=P('/tmp/tama-nunito-original.h').read_text()
heading=old[old.index('static const struct',old.index('nunito_zip_20')):]
heading=heading.replace('static EXT_RAM_BSS_ATTR uint8_t nunito_data_28[8681];','')
def harden(m):
 raw=zlib.decompress(bytes(map(int,m[1].split(','))))
 raw=bytes(((3 if b>>6 >= 2 else 0)<<6)|(b&63) for b in raw)
 return 'nunito_zip_28[]={'+','.join(map(str,zlib.compress(raw,9)))+'};'
heading=re.sub(r'nunito_zip_28\[\]=\{([^}]+)\};',harden,heading)
zipdata=zlib.compress(data,9)
p.write_text('/* Monocraft, SIL OFL 1.1. See docs/MONOCRAFT-OFL.txt. */\n'
 'static const struct {uint16_t offset;uint8_t width;} nunito_20[95]={'+','.join('{%d,%d}'%x for x in meta)+'};\n'
 'static const uint8_t nunito_zip_20[]={'+','.join(map(str,zipdata))+'};\n'+heading+
 f'static EXT_RAM_BSS_ATTR uint8_t nunito_data_20[{len(data)}];\nstatic EXT_RAM_BSS_ATTR uint8_t nunito_data_28[8681];\n')
def png(path,w,h,pix):
 def chunk(t,b): return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b)&0xffffffff)
 raw=b''.join(b'\0'+bytes(pix[y*w*3:(y+1)*w*3]) for y in range(h))
 P(path).write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
out=P('../../outputs/tamanest-116-cores/monocraft-grid');out.mkdir(parents=True,exist_ok=True)
def glyphs(m,d,h,text):
 for c in text:
  off,w=m[ord(c)-32];p=off
  for y in range(h):
   x=0
   while x<w:
    b=d[p];p+=1;n=(b&63)+1
    for k in range(n): yield x+k,y,b>>6,w,c
    x+=n
def draw_text(pix,N,m,d,h,text,x,y,fg,bg):
 for c in text:
  off,w=m[ord(c)-32];p=off
  for yy in range(h):
   xx=0
   while xx<w:
    b=d[p];p+=1;n=(b&63)+1;a=3 if b>>6 >= 2 else 0
    if a:
     for k in range(n):
      X=x+xx+k;Y=y+yy
      if 0<=X<N and 0<=Y<N:
       i=(Y*N+X)*3
       pix[i:i+3]=bytes((fg[j]*a+bg[j]*(3-a)+1)//3 for j in range(3))
    xx+=n
  x+=w
for f in (1,2,3):
 N=128*f;m,d=read('/tmp/mc-%d.h'%f)
 bg=(239,237,231);sel=(173,198,180);fg=(24,37,31)
 pix=bytearray(bytes(bg)*(N*N))
 draw_text(pix,N,m,d,15*f,'Settings',4*f,2*f,fg,bg)
 for i,t in enumerate(['Display','Sound','Roms','Device','Menu Shell']):
  y=(23+i*20)*f
  b=sel if i==0 else bg
  for Y in range(y,min(N,y+19*f)):
   pix[(Y*N+2*f)*3:(Y*N+126*f)*3]=bytes(b)*(124*f)
  draw_text(pix,N,m,d,15*f,t,6*f,y+2*f,fg,b)
 png(out/f'preview-{N}.png',N,N,pix)
 if f==1:
  cell=12
  zoom=bytearray()
  for y in range(N*cell):
   for x in range(N*cell):
    i=((y//cell)*N+x//cell)*3
    rgb=pix[i:i+3]
    if x%cell==0 or y%cell==0: rgb=bytes(v*80//100 for v in rgb)
    zoom.extend(rgb)
  png(out/'grid-128-zoom.png',N*cell,N*cell,zoom)

 # nearest-neighbor panel preview, optional virtual 128 grid
 for grid in (False,True):
  panel=bytearray()
  for y in range(480):
   for x in range(480):
    i=((y*N//480)*N+x*N//480)*3
    rgb=pix[i:i+3]
    if grid and ((x*128//480 != max(0,x-1)*128//480) or (y*128//480 != max(0,y-1)*128//480)):
     rgb=bytes(int(v*.72) for v in rgb)
    panel.extend(rgb)
  png(out/f'panel-{N}{"-grid128" if grid else ""}.png',480,480,panel)
