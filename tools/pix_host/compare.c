#include "pix_session.h"
#include "pix_machine.h"
#include "esp_timer.h"
#include <assert.h>
#include <string.h>
static uint16_t frame[16384],prev[16384];
int main(int argc,char **argv){
 long long start=esp_timer_get_time();
 assert(pix_session_open(argv[1],12345));
 long long opened=esp_timer_get_time(),first=0;
 unsigned changes=0,render=0,strips=0,hash=2166136261u;
 FILE *save=tmpfile(); assert(save);
 for(int i=0;i<600;i++){
 if(i==200)assert(pix_session_save(save));
 if(i==250){
 pix_session_close();assert(pix_session_open(argv[1],12345));
 uint32_t reads,hits,bytes,after;pix_session_io(&reads,&hits,&bytes);
 rewind(save);assert(pix_session_restore(save));pix_session_io(&after,&hits,&bytes);
 fprintf(stderr,"restore_extra_reads=%u\n",after-reads);
 assert(after==reads);
 }
 if(i==400){assert(pix_session_restart());memset(frame,0,sizeof frame);}
 assert(!pix_session_frame(i%90>=30&&i%90<35?2:0,frame));
 static uint16_t ref[16384];
 if(argc>2)pix_picture565(frame);
 else if(!i||i==150||i==251||i==400||pix_session_picture_changed())memcpy(ref,frame,sizeof frame);
 if(argc==2)assert(!memcmp(ref,frame,sizeof frame));
 printf("%d %lld %08llx %08llx %08x\n",i,(long long)pix_clock(),pix_stat(PIX_STAT_CYCLES),pix_stat(PIX_STAT_RAM_PAGES_LOST),hash);
 render+=pix_session_picture_changed();
 if(!i||memcmp(frame,prev,sizeof frame)){
 if(!first&&memcmp(frame,prev,sizeof frame))first=esp_timer_get_time()-start;
 ++changes;
 for(int y=0;y<384;y+=8)strips+=!i||memcmp(frame+y/3*128,prev+y/3*128,256*((y+7)/3-y/3+1))!=0;
 memcpy(prev,frame,sizeof frame);
 }
 for(int j=0;j<16384;j++)hash=(hash^frame[j])*16777619u;
 int16_t audio[256];int n;
 while((n=pix_session_audio(audio,256))>0)for(int j=0;j<n;j++)hash=(hash^(uint16_t)audio[j])*16777619u;
 if(i==200||i==399||i==599){
    FILE *check=tmpfile();assert(check&&pix_session_save(check));rewind(check);
    /* Exclude host pointers in PixState and resulting CRC. Compare flash,
       ARM state and RAM. Verify PixState through the live round trip above. */
    uint32_t index,h[8];
    for(;;){
      assert(fread(&index,4,1,check)==1); if(index==UINT32_MAX)break;
      hash=(hash^index)*16777619u;
      for(int j=0;j<4096;j++){int c=fgetc(check);assert(c!=EOF);hash=(hash^c)*16777619u;}
    }
    assert(fread(h,4,8,check)==8);
    for(unsigned j=0;j<h[4];j++){int c=fgetc(check);assert(c!=EOF);hash=(hash^c)*16777619u;}
    assert(!fseek(check,h[3],SEEK_CUR));
    long at=ftell(check); assert(!fseek(check,-4,SEEK_END));long end=ftell(check);
    assert(end>at && !fseek(check,at,SEEK_SET));
    for(;at<end;at++){int c=fgetc(check);assert(c!=EOF);hash=(hash^c)*16777619u;}
    assert(!ferror(check));fclose(check);
 }
 }
 uint32_t rd,hits,bytes; pix_session_io(&rd,&hits,&bytes);printf("reads=%u hits=%u bytes=%u state=%x\n",rd,hits,bytes,hash);
 uint64_t t[5];pix_session_perf(t);
 printf("%s open=%lld first_nonzero=%lld cpu=%llu ppu=%llu io=%llu pages=%llu render=%u changed=%u strips=%u/28800 hash=%x\n",argv[1],opened-start,first,t[0],t[1],t[3],t[4],render,changes,strips,hash);
 fclose(save);pix_session_close();
}
