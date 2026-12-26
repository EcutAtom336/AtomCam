#pragma once

#include <stdbool.h>

/* Single caller: hardware check UI. Positive status = current pass (1-based). */
enum { BENCH_DONE = 0, BENCH_FAILED = -1, BENCH_CANCELLED = -2, BENCH_PASSES = 8 };
void storage_bench_start(unsigned drive);
int storage_bench_status(void);
void storage_bench_cancel(void);
