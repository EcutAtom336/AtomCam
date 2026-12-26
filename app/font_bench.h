#pragma once
#include <stdbool.h>

/* Only before app_init(), while the UI has no external font references. */
bool font_bench_run(void);
