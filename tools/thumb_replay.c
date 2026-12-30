/* SPDX-License-Identifier: GPL-3.0-only
 * Read-only host replay for the H717CP01 + cycle CSV fixtures. Compare stdout
 * and the optional final checkpoint byte-for-byte. Timings go to stderr. */
#include "h717_core.h"
#include "h717_cpu.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern void h717_c_machine_copy_display(const H717Machine *,uint16_t *);
static bool read_rom(void *f, uint32_t off, uint8_t *dst, size_t len)
{
    return !fseek(f,off,SEEK_SET) && fread(dst,1,len,f)==len;
}

static bool write_state(void *f,const uint8_t *data,size_t count)
{
    return fwrite(data,1,count,f)==count;
}

static void exception(void *context,uint64_t cycles,uint32_t id,uint32_t pc,uint32_t vector)
{
    ++*(unsigned *)context;
    printf("irq,%" PRIu64 ",%u,%08x,%08x\n", cycles,id,pc,vector);
}

static int replay(H717Machine *m, FILE *schedule, int control)
{
    char line[256],kind[16];
    H717Stats initial,stats;
    unsigned irq_count=0, buttons=0;
    static uint16_t before[16384],after[16384];
    h717_c_machine_copy_display(m,before);
    h717_c_machine_set_exception_trace(m,exception,&irq_count);
    h717_stats(m,&initial);
    stats=initial;
    if (!fgets(line,sizeof line,schedule) || !fgets(line,sizeof line,schedule)) return 1;
    clock_t start=clock();
    while (fgets(line,sizeof line,schedule)) {
        uint64_t target;
        unsigned value;
        if (sscanf(line,"%*[^,],%*[^,],%" SCNu64 ",%15[^,],%u",&target,kind,&value)!=3)
            return 1;
        h717_c_machine_set_te_deadline(m,target>64 ? target-64 : 0);
        while (stats.cycles<target) {
            uint64_t last=stats.instructions, prev=stats.cycles;
            uint32_t frame=stats.frames;
            if (h717_step(m,target-stats.cycles>32768 ? 4096 : 1)) return 1;
            h717_stats(m,&stats);
            if (stats.instructions==last && stats.cycles==prev) return 1;
            if (stats.frames!=frame) {
                unsigned pixels=0;
                h717_c_machine_copy_display(m,after);
                for (unsigned i=0;i<16384;i++) pixels+=before[i]!=after[i];
                memcpy(before,after,sizeof before);
                printf("lcd,%u,%" PRIu64 ",%016" PRIx64 ",%u\n",stats.frames,stats.cycles,
                       h717_c_machine_frame_hash(m),pixels);
            }
            uint8_t uart[256];
            size_t bytes=h717_uart_tx(m,uart,sizeof uart);
            for(size_t i=0;i<bytes;i++) printf("uart,%02x\n",uart[i]);
        }
        printf("%s,%" PRIu64 ",%" PRIu64 ",%u,%08x\n",kind,target,stats.cycles,value,stats.pc);
        if (!strcmp(kind,"end")) {
            fprintf(stderr,"inputs=%u irq=%u guest=%" PRIu64 " ins=%" PRIu64 " cpu_ms=%.3f\n",
                    buttons,irq_count,stats.cycles-initial.cycles,stats.instructions-initial.instructions,
                    1000.0*(clock()-start)/CLOCKS_PER_SEC);
            return buttons!=value || ferror(schedule) || ferror(stdout);
        }
        if (!strcmp(kind,"clock")) h717_clock(m,value);
        else if (!strcmp(kind,"buttons") || !strcmp(kind,"initial")) {
            if (!strcmp(kind,"buttons")) ++buttons;
            h717_buttons(m,control?0:value);
        } else return 1;
        h717_stats(m,&stats);
    }
    return 1;
}

int main(int argc,char **argv)
{
    if(argc<4 || argc>5) {
        fprintf(stderr,"usage: thumb_replay ROM CHK CSV [new-output.chk]\n");
        return 2;
    }
    FILE *rom=fopen(argv[1],"rb"), *chk=fopen(argv[2],"rb"), *events=fopen(argv[3],"r");
    static uint8_t buf[4194321];
    if(!rom || !chk || !events || fseek(rom,0,SEEK_END)) return 2;
    long len=ftell(rom);
    if(len<=0) return 2;
    size_t n=fread(buf,1,sizeof buf,chk);
    H717Machine *m=h717_create_reader(read_rom,rom,len);
    int err=!m || ferror(chk) || n==sizeof buf || !h717_checkpoint_restore(m,buf,n) ||
            !h717_glacier_te_setup(m,true,getenv("THUMB_TE_CACHE")!=NULL) ||
            replay(m,events,getenv("THUMB_CONTROL")!=NULL);
    if (!err && argc==5) {
        FILE *out=fopen(argv[4],"wbx");
        if(!out) err=1;
        else {
            err=!h717_checkpoint_write(m,write_state,out);
            if(fclose(out)) err=1;
        }
    }
    if (m) h717_destroy(m);
    fclose(events); fclose(chk); fclose(rom);
    return err;
}
