#include <stdio.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include "esp_err.h"
#include "esp_flash.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_defs.h"
#include "storage_guard.inc"
extern FILE *__real_fopen(const char*,const char*);
FILE *__wrap_fopen(const char*p,const char*m){if(!m||m[0]!='r'||(m[1]&&!(m[1]=='b'&&!m[2]))){errno=EROFS;return NULL;}return __real_fopen(p,m);}

#include "nvs.h"
esp_err_t __wrap_nvs_open(const char *name,nvs_open_mode_t mode,nvs_handle_t *out){(void)name;(void)mode;if(out)*out=0;return ESP_ERR_NVS_NOT_INITIALIZED;}
esp_err_t __wrap_nvs_open_from_partition(const char *part,const char *name,nvs_open_mode_t mode,nvs_handle_t *out){(void)part;return __wrap_nvs_open(name,mode,out);}
