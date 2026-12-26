import CoreText
import CoreGraphics
import Foundation
let cg=CGFont(CGDataProvider(url:URL(fileURLWithPath:CommandLine.arguments[1]) as CFURL)!)!
let f=CTFontCreateWithGraphicsFont(cg,CGFloat(cg.unitsPerEm),nil,nil)
print("/* Monocraft by Idrees Hassan, SIL OFL 1.1. Grid cells sampled from font outlines. */")
print("static const uint8_t mc_grid[95][10]={")
for c in 32...126 {
 var u=UniChar(c),g=CGGlyph()
 CTFontGetGlyphsForCharacters(f,&u,&g,1)
 let path=CTFontCreatePathForGlyph(f,g,nil)
 let minX=path?.boundingBoxOfPath.minX ?? 0
 let phase=Int(round(minX)) % 120
 var rows=[String]()
 for y in 0..<10 {
  var bits=0
  for x in 0..<6 {
   let p=CGPoint(x:phase+60+x*120,y:900-y*120)
   if path?.contains(p,using:.winding) == true {bits |= 1<<x}
  }
  rows.append(String(bits))
 }
 print("{"+rows.joined(separator:",")+"},")
}
print("};")
