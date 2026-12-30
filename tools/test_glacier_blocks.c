// White-box differential test. Link with h717_cpu.c and pass the Glacier ROM.
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"

static bool read_image_file(void *file, uint32_t offset, uint8_t *buffer, size_t size)
{
    return !fseek(file, offset, SEEK_SET) && fread(buffer, 1, size, file) == size;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    assert(file && !fseek(file, 0, SEEK_END));
    H717Machine *m = h717_create_reader(read_image_file, file, ftell(file));
    assert(m);
    for (unsigned selector = 0; selector < 4; ++selector)
    for (unsigned i = 0; i < 256; ++i) {
        h717_c_registers *regs = m->regs;
        regs->pc = 0x648c;
        regs->msp = 0x18001000;
        regs->control = 0;
        regs->r[5] = 0x18002000;
        regs->r[8] = i;
        regs->r[10] = selector;
        regs->r[11] = 20;
        regs->r[1] = 0;
        regs->xpsr = 0x01000000;
        m->pending_cycles = i % 128;
        blitter_store32(m->sram + 0x1024, 0x18003000);
        blitter_store32(m->sram + 0x1028, i % 5);
        memset(m->sram + 0x3000, i, 32);
        memset(m->sram + 0x2000, 5, 128);
        for (unsigned j = 0; j < 8; ++j) m->sram[0xedb4 + j] = i + j;
        H717Machine original = *m;
        h717_c_registers before = *regs;
        unsigned count = glacier_render_blocks(m, 100);
        assert(count > 0 && count <= 100);
        h717_c_registers expected = *regs;
        uint64_t cycles = m->stats.cycles;
        uint32_t pending = m->pending_cycles;
        uint8_t pixels[128];
        memcpy(pixels, m->sram + 0x2000, sizeof pixels);
        *m = original;
        *regs = before;
        memset(m->sram + 0x2000, 5, sizeof pixels);
        for (unsigned j = 0; j < count; ++j) assert(!h717_step(m, 1));
        assert(!memcmp(&expected, regs, sizeof expected));
        assert(cycles == m->stats.cycles && pending == m->pending_cycles);
        assert(!memcmp(pixels, m->sram + 0x2000, sizeof pixels));
    }
    m->regs->pc = 0x648c;
    m->pending_cycles = 255;
    assert(!glacier_render_blocks(m, 100));
    m->pending_cycles = 0;
    m->dma.irq = true;
    assert(!glacier_render_blocks(m, 100));
    m->dma.irq = false;
    m->regs->r[5] = 0x40000000;
    assert(!glacier_render_blocks(m, 100));
    m->regs->r[5] = 0x18002000;
    m->pram[0x648c] ^= 1;
    ++m->pram_generation;
    assert(!glacier_render_blocks(m, 100));
    h717_destroy(m);
    fclose(file);
    puts("Glacier blocks passed");
}
