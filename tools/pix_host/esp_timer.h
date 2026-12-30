#include <time.h>
static inline long long esp_timer_get_time(void){return ((long long)clock()*1000000)/CLOCKS_PER_SEC;}
