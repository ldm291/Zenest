import CoreText
import CoreGraphics
import Foundation
let font = CGFont(CGDataProvider(url: URL(fileURLWithPath:CommandLine.arguments[1]) as CFURL)!)!
let factor=Int(CommandLine.arguments[2])!
let size=12*factor, height=15*factor
let f=CTFontCreateWithGraphicsFont(font,CGFloat(size),nil,nil)
var data=[Int](), meta=[String]()
for c in 32...126 {
 var code=UniChar(c),g=CGGlyph()
 CTFontGetGlyphsForCharacters(f,&code,&g,1)
 var adv=CGSize.zero
 CTFontGetAdvancesForGlyphs(f,.horizontal,&g,&adv,1)
 let w=max(1,Int(ceil(adv.width)))
 let ctx=CGContext(data:nil,width:w,height:height,bitsPerComponent:8,bytesPerRow:w,space:CGColorSpaceCreateDeviceGray(),bitmapInfo:0)!
 ctx.setFillColor(gray:1,alpha:1)
 ctx.setShouldAntialias(true)
 var pos=CGPoint(x:0,y:2*factor)
 CTFontDrawGlyphs(f,&g,&pos,1,ctx)
 let px=ctx.data!.assumingMemoryBound(to:UInt8.self)
 meta.append("{\(data.count),\(w)}")
 for y in 0..<height {
  var x=0
  while x<w {
   let q=min(3,(Int(px[y*w+x])*3+127)/255)
   var n=1
   while x+n<w && n<64 && min(3,(Int(px[y*w+x+n])*3+127)/255)==q {n+=1}
   data.append(q*64+n-1); x+=n
  }
 }
}
print("static const struct {uint16_t offset;uint8_t width;} mono_mc[95]={"+meta.joined(separator:",")+"};")
print("static const uint8_t mono_data[]={"+data.map(String.init).joined(separator:",")+"};")
