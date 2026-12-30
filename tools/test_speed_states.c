/* SPDX-License-Identifier: GPL-3.0-only
 * Emit private snapshots to a temporary comparison stream. Never touch
 * the input images. Chunk boundaries match the 4096-instruction run. */
#include "h717_core.h"
#include <assert.h>
#include <stdio.h>

static bool read_image(void *ctx, uint32_t address, uint8_t *dest, size_t length)
{
    return !fseek(ctx,address,SEEK_SET) && fread(dest,1,length,ctx)==length;
}

static bool emit(void *ctx,const uint8_t *data,size_t size)
{
    return fwrite(data,1,size,ctx)==size;
}

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *file=fopen(argv[1],"rb");
    assert(file && !fseek(file,0,SEEK_END));
    H717Machine *m=h717_create_reader(read_image,file,ftell(file));
    assert(m);
    H717Stats s={0};
    for (unsigned target=5000000;target<=100000000;target+=5000000) {
        while (s.cycles<target) {
            h717_buttons(m,s.cycles>=2000000 && s.cycles<2600000 ? 2 : 0);
            assert(!h717_step(m,4096));
            h717_stats(m,&s);
        }
        assert(h717_checkpoint_write(m,emit,stdout));
    }
    assert(!fflush(stdout));
    h717_destroy(m);
    fclose(file);
}
