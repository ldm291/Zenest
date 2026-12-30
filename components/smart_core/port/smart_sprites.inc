/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Smart worker is the only writer to guest registers, sprite RAM and
 * tile memory. Build a fresh index from the selected live/snapshot view.
 * The index dies before the next CPU/DMA slice. No heap or shared cache. */
#if SMART_BANDS
/* 128 LCD lines, 8 lines/band, 256 sprites. Dense masks, 640 bytes.
 * Bits follow sprite order, so CTZ iteration preserves blending order. */
typedef struct {
    uint32_t priority[4][8];
    uint32_t band[16][8];
} SmartSpriteIndex;

static void ppu_index_sprites(SmartSpriteIndex *idx, int y0)
{
    memset(idx,0,sizeof *idx);
    unsigned ctrl=VR(0x7042);
    if (!(ctrl&1)) return;
    unsigned count=ctrl>>8;
    if (!count) count=256;
    for (unsigned i=0; i<count; ++i) {
        const uint16_t *s=ppu_spr+4*i;
        if (!s[0]) continue;
        unsigned attr=s[3];
        int h=8<<((attr>>6)&3), y=(int16_t)s[2];
        if (!(ctrl&2)) y=128-y-h/2;
        /* Wrap relative to the LCD window, retaining the visible tail
         * of a sprite starting just above its top. Max height is 64. */
        int top=(y-y0)&511;
        if (top>=448) top-=512;
        int end=top+h;
        if (top>=128 || end<=0) continue;
        unsigned word=i>>5;
        uint32_t bit=1u<<(i&31);
        idx->priority[(attr>>12)&3][word]|=bit;
        unsigned first=(top<0?0:top)>>3, last=(end>128?127:end-1)>>3;
        for (unsigned b=first; b<=last; ++b) idx->band[b][word]|=bit;
    }
}
#else
/* Smaller, priority-only path measured separately on S3. */
typedef struct { uint16_t first[4], next[256]; } SmartSpriteIndex;
static void ppu_index_sprites(SmartSpriteIndex *idx, int y0)
{
    (void)y0;
    for (unsigned p=0; p<4; ++p) idx->first[p]=256;
    unsigned ctrl=VR(0x7042);
    if (!(ctrl&1)) return;
    unsigned count=ctrl>>8;
    if (!count) count=256;
    while (count) {
        unsigned i=--count;
        if (!ppu_spr[4*i]) continue;
        unsigned p=(ppu_spr[4*i+3]>>12)&3;
        idx->next[i]=idx->first[p];
        idx->first[p]=i;
    }
}
#endif
static void ppu_indexed_line(const SmartSpriteIndex *idx, unsigned row,
                             unsigned bank, unsigned line, int p, uint32_t gfx)
{
#if SMART_BANDS
    if (row>=128 || line>=512) {
        ppu_draw_sprites(bank,0,line,p,gfx);
        return;
    }
    for (unsigned word=0; word<8; ++word) {
        uint32_t bits=idx->band[row>>3][word]&idx->priority[p][word];
        while (bits) {
            unsigned i=32*word+__builtin_ctz(bits);
            bits&=bits-1;
            ppu_draw_sprite(bank,0,line,p,gfx,4*i);
        }
    }
#else
    (void)row;
    for (unsigned i=idx->first[p]; i<256; i=idx->next[i])
        ppu_draw_sprite(bank,0,line,p,gfx,4*i);
#endif
}
