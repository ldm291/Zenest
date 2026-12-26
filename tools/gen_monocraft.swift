import CoreText
import CoreGraphics
import Foundation
let font = CGFont(CGDataProvider(url: URL(fileURLWithPath:CommandLine.arguments[1]) as CFURL)!)!
print("/* Monocraft, SIL OFL 1.1. Generated offline, 4 coverage levels. */")
for size in [20,28] {
 let f=CTFontCreateWithGraphicsFont(font, CGFloat(size == 20 ? 9 : 11), nil,nil)
 var data=[Int](), meta=[String]()
 for c in 32...126 {
  var code=UniChar(c),g=CGGlyph()
  CTFontGetGlyphsForCharacters(f,&code,&g,1)
  var adv=CGSize.zero
  CTFontGetAdvancesForGlyphs(f,.horizontal,&g,&adv,1)
  let w=max(1,Int(ceil(adv.width))), h=(size == 20 ? 11 : 13)
  let ctx=CGContext(data:nil,width:w,height:h,bitsPerComponent:8,bytesPerRow:w,space:CGColorSpaceCreateDeviceGray(),bitmapInfo:0)!
  ctx.setFillColor(gray:1,alpha:1);ctx.setShouldAntialias(true)
  var pos=CGPoint(x:0,y:2)
  CTFontDrawGlyphs(f,&g,&pos,1,ctx)
  let px=ctx.data!.assumingMemoryBound(to:UInt8.self)
  meta.append("{\(data.count),\(w)}")
  for y in 0..<h {
   var x=0
   while x<w {
    let q=min(3,(Int(px[y*w+x])*3+127)/255)
    var n=1
    while x+n<w && n<64 && min(3,(Int(px[y*w+x+n])*3+127)/255)==q {n+=1}
    data.append(q*64+n-1);x+=n
   }
  }
 }
 print("static const struct {uint16_t offset;uint8_t width;} nunito_\(size)[95]={"+meta.joined(separator:",")+"};")
 print("static const uint8_t nunito_data_\(size)[]={"+data.map(String.init).joined(separator:",")+"};")
}
