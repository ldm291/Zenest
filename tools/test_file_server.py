"""Exercise File Transfer start/stop with a fragmented DMA heap and injected failures."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / "main/file_server.c").read_text()
code = r'''
#include <assert.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 4
#define ESP_ERR_NO_MEM 5
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define MALLOC_CAP_DMA 8
#define pdPASS 1
#define pdTRUE 1
#define eSuspended 3
#define HTTP_GET 1
#define HTTP_POST 2
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
typedef void *httpd_handle_t, *QueueHandle_t, *TaskHandle_t;
typedef int esp_err_t, httpd_req_t;
typedef struct { int max_open_sockets, stack_size, task_caps, max_uri_handlers;
    int recv_wait_timeout,send_wait_timeout; bool lru_purge_enable; } httpd_config_t;
typedef struct { const char *uri; int method; esp_err_t (*handler)(httpd_req_t *); } httpd_uri_t;
static int s_st, failure, allocations, registered;
static bool s_stopping;
static char s_sh_uri[16];
static void *take(void){ ++allocations; return malloc(1); }
static void release(void *ptr){ assert(ptr && allocations>0); --allocations; free(ptr); }
static void *heap_caps_malloc(size_t len, unsigned caps) {
    assert(len==8192);
    if (failure==1 || caps & MALLOC_CAP_DMA) return NULL;
    assert(caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    return take();
}
#define heap_caps_free release
#define vTaskDeleteWithCaps release
#define vQueueDelete release
#define httpd_stop release
#define xQueueReceive(q,j,t) 0
#define xQueueSend(q,j,t) ((void)0)
#define httpd_req_async_handler_complete(x) ((void)0)
#define eTaskGetState(t) eSuspended
#define vTaskDelay(t) ((void)0)
static void *xQueueCreate(size_t count,size_t bytes){return failure==2 ? NULL : take();}
static void worker_task(void *p){}
static int xTaskCreateWithCaps(void (*fn)(void *),const char *name,int size,void *arg,
                               int priority, TaskHandle_t *task,unsigned caps) {
    assert(size==8192 && caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (failure==3) return 0;
    *task=take(); return pdPASS;
}
static int httpd_start(httpd_handle_t *h,httpd_config_t *c) {
    assert(c->stack_size==8192 && c->task_caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    assert(c->max_open_sockets+3<=10 && c->max_uri_handlers==9);
    registered=0;
    if (failure==4) return 12;
    *h=take(); return ESP_OK;
}
static int httpd_register_uri_handler(httpd_handle_t h,const httpd_uri_t *u){
    assert(h && u->uri && u->handler); ++registered;
    return failure==4+registered?13:ESP_OK;
}
static int api(httpd_req_t *r) {return ESP_OK;}
#define h_root api
#define h_list api
#define h_get api
#define h_put api
#define h_del api
#define h_mkdir api
#define h_move api
#define h_copy api
#define h_restore api
void file_server_stop(void);
'''
code += src[src.index('#define FBUF'):src.index('static volatile bool s_stopping;')]
code += src[src.index('static esp_err_t transfer_fail('):src.index('void file_server_stop(void)\n{')]
code += src[src.index('void file_server_stop(void)\n{'):].split('\n}',1)[0]+'\n}\n'
code += r'''
int main(void) {
    for (int i=1;i<=13;i++) {
        failure=i;
        assert(file_server_start("123456")==(i<4?ESP_ERR_NO_MEM:i==4?12:13));
        assert(!s_buf && !s_srv && !s_worker && !s_jobs && !s_code[0] && allocations==0);
        failure=0;
        assert(file_server_start("654321")==ESP_OK && registered==9 && !s_stopping);
        assert(file_server_start("123456")==ESP_OK && !strcmp(s_code,"654321"));
        file_server_stop(); file_server_stop();
        assert(!allocations && !s_code[0]);
    }
    s_srv=take();
    assert(file_server_start("123456")==ESP_ERR_INVALID_STATE);
    file_server_stop();
    assert(!allocations);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(["clang","-std=c11","-O1","-fsanitize=address,undefined",
                    "-x","c","-","-o","test"],input=code,text=True,cwd=tmp,check=True)
    subprocess.run(["./test"],cwd=tmp,check=True)
print("PASS: PSRAM startup, 9 routes, 13 injected failures with retries, repeated stop, share conflict")
