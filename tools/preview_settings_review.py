from pathlib import Path
import re,struct,zlib,html
root=Path(__file__).resolve().parents[1]
out=root.parents[1]/'outputs/tamanest-116-cores/settings-review'
out.mkdir(parents=True,exist_ok=True)
g=[list(map(int,r.split(','))) for r in re.findall(r'\{([\d,]+)\}',(root/'main/font_monocraft_grid.h').read_text())]
pages={
'Home':['CONTINUE >','TMGC >','SETTINGS >','TOOLS >','POWER OFF'],
'TMGC':['COLOR >','CLASSIC >','DIGIMON >','OTHER >'],
'Digimon':['COLOR >','CLASSIC >'],
'Settings':['DISPLAY >','SOUND|35%','ROMS >','DEVICE >'],
'Display':['BRIGHTNESS|40%','PICTURE >','MENU >'],
'Picture':['LCD >','VIVID|100%'],
'LCD':['COLOR|ON','EFFECT|MATRIX','INTENSITY|1X','ON SHELL|OFF'],
'Menu':['THEME >','MODE|LIGHT','MENU BAR|DARK','LOADING|SPIN','SORT|OLDEST','SHELL|OFF'],
'Shell':['INSIDE >','OUTSIDE >','SHAPE >','ART >','SHELL|OFF'],
'Roms':['FOLDER|AUTO','LOAD >'],
'Device':['BUTTONS|BOTTOM','TIME >','UPDATE >'],
'Time':['MANUAL >','AUTO','ZONE >','FORMAT|12H'],
'Update':['CHECK ONLINE','WI-FI >','SD CARD|NONE','BOARD|AMOLED 2.16'],
'Tools':['SCREENSHOTS >','FILE TRANSFER >'],
'File Transfer':['USB','WI-FI TRANSFER'],
'Quick Menu':['BRIGHTNESS|40%','SOUND|35%','PICTURE >','SHELL >','GAME >','SCREENSHOT','EXIT','POWER OFF','RESTART ROM','EXPORT SAVE'],
'Game':['AUDIO >','GAME SPEED|X1','CLOCK SYNC|OFF'],
'Audio':['ORIGINAL','FILTERED','ENHANCED','PIEZO'],
'Game picture':['SIZE >','LCD >','VIVID|100%'],
'Size':['128x128px','256x256px','384x384px','448x448px','480x480px'],
'Game shell':['SHELL COLOURS >','CUSTOM SHELLS >','TEXT COLOUR|AUTO','STATUS BARS|ON','CLOCK|ON','BATTERY|ICON'],
'LCD effect':['OFF','GRID','MATRIX','STRIPE'],
}
bg=(180,230,204); band=(156,212,184); fg=(18,52,38); outer=(200,184,236)
def png(path,w,h,p):
 def chunk(t,b):return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b)&0xffffffff)
 raw=b''.join(b'\0'+p[y*w*3:(y+1)*w*3] for y in range(h))
 path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''))
def case(t):
 acr={'TMGC','LCD','USB','ROM','RAM','CPU','SD','NVS','QSPI','RGB','DMA','IRAM','PSRAM','OTA','FX','DLC','AOT','AM','PM','WI-FI'}
 return re.sub(r'[A-Z]+(?:-[A-Z]+)*',lambda m:m[0] if m[0] in acr else m[0][0]+m[0][1:].lower(),t).replace('X','x') if t.isupper() else t
def render(title,items,top):
 p=bytearray(bytes(bg)*480*480)
 def rect(x,y,w,h,c):
  x0=max(0,x);x1=min(480,x+w)
  if x1<=x0:return
  for yy in range(max(0,y),min(480,y+h)):
   p[(yy*480+x0)*3:(yy*480+x1)*3]=bytes(c)*(x1-x0)
 def width(t,s):
  return max((i*6+b+1 for i,ch in enumerate(t) for row in g[ord(ch)-32] for b in range(6) if row>>b&1),default=0)*s*4
 def txt(t,x,y,s):
  for ch in t:
   if not 32<=ord(ch)<=126:ch='?'
   for r,bits in enumerate(g[ord(ch)-32]):
    for b in range(6):
     if bits>>b&1:rect(x+b*s*4,y+r*s*4,s*4,s*4,fg)
   x+=24*s
 rect(0,0,480,480,bg)
 rect(0,48,480,64,band)
 txt(case(title[:18]),16,56,1)
 for i,item in enumerate(items[top:top+5]):
  y=112+i*72
  if i==0:rect(0,y,480,72,band)
  parts=item.split('|');label=parts[0];val=parts[1] if len(parts)>1 else ''
  qual=''
  if label.endswith(' >'):label=label[:-2];val='>'
  if ' / ' in label:label,qual=label.split(' / ',1)
  vs=2 if val=='>' else 1
  room=448-(width(val,vs)+16 if val else 0)
  aliases={'BRIGHTNESS':'BRIGHT','SATURATION':'VIVID','LCD COLOURS':'LCD COLOR','LCD EFFECT':'LCD FX','SET FROM INTERNET':'SET ONLINE','SET BY HAND':'SET HAND','TIME ZONE':'TIMEZONE','FILE TRANSFER':'TRANSFER','SAVE & POWER OFF':'SAVE + OFF','RESTART ROM':'RESTART','SCREENSHOTS':'SHOTS','CUSTOM SHELLS':'CUSTOM','SHELL ART':'CUSTOM','MENU BAR':'BAR','SHELL COLOURS':'COLOR','TEXT COLOUR':'TEXT','COLOUR':'COLOR','CHECK ONLINE':'ONLINE','WI-FI TRANSFER':'WI-FI','SAVE & QUIT':'SAVE + EXIT','EXPORT SAVE':'EXPORT','STATUS BARS':'BARS','GAME SPEED':'SPEED','CLOCK SYNC':'SYNC'}
  label=aliases.get(label,label)
  scale=2
  cap=max(0,int(room//48))
  chars=list(label)
  for j in range(len(chars)-1,0,-1):
   if len(chars)<=cap:break
   if chars[j] in 'AEIOU' and chars[j-1]!=' ':del chars[j]
  label=''.join(chars[:cap])
  txt(case(label),16,y,scale)
  if qual and width(label,2)+width(qual,1)+16 <= 448-width(val,2)-16:
   txt(case(qual),464-width(val,2)-28-width(qual,1),y+28,1)
  if val:txt(case(val),464-width(val,vs),y+(28 if vs==1 else 0),vs)
 return p
def render_swatches():
 p=bytearray(bytes(bg)*480*480)
 def rect(x,y,w,h,c):
  for yy in range(max(0,y*3),min(480,(y+h)*3)):
   x0=max(0,x*3);x1=min(480,(x+w)*3)
   p[(yy*480+x0)*3:(yy*480+x1)*3]=bytes(c)*(x1-x0)
 src=(root/'main/main.c').read_text()
 section=src.split('static const MenuTheme THEMES[] = {',1)[1].split('#define THEME_N',1)[0]
 colors=[tuple(int(v,0) for v in rgb) for rgb in re.findall(r'RGB565\((0x[\da-fA-F]+|\d+),\s*(0x[\da-fA-F]+|\d+),\s*(0x[\da-fA-F]+|\d+)\)',section)]
 count=len(colors)//7
 for i in range(count):
  x=7+(i%4)*37;y=(160-(((count+3)//4-1)*25+18))//2+(i//4)*25
  if i==0:rect(x-2,y-2,34,22,fg)
  rect(x,y,30,18,colors[i*7])
  rect(x,y+12,22,6,colors[i*7+3])
  rect(x+22,y+12,8,6,colors[i*7+2])
 return p
entries=[]
for title,items in pages.items():
 for top in range(0,len(items),5):
  name=f'page-{len(entries)+1:02}.png';png(out/name,480,480,render(title,items,top))
  entries.append((title+(f' · {top//5+1}' if len(items)>5 else ''),name))
png(out/'theme-swatches.png',480,480,render_swatches())
entries.append(('Theme · swatches','theme-swatches.png'))
(out/'index.html').write_text('''<!doctype html><meta charset="utf-8"><title>TamaNest Settings preview</title><style>body{background:#202522;color:#eef4ef;font:16px system-ui;margin:24px}main{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:20px}figure{margin:0;background:#303832;padding:12px;border-radius:12px}img{width:100%;image-rendering:pixelated}figcaption{padding:8px}a{color:inherit}</style><h1>TamaNest · Settings preview</h1><p>Layout mô phỏng thẻ menu với glyph Monocraft từ source. Giá trị và màu là ví dụ. Các màn nhập liệu, danh sách ROM và tùy chọn động có bố cục riêng. Bấm ảnh để xem 480 × 480.</p><main>'''+''.join(f'<figure><a href="{n}"><img src="{n}"></a><figcaption>{html.escape(t)}</figcaption></figure>' for t,n in entries)+'</main>')
print(out, len(entries))
