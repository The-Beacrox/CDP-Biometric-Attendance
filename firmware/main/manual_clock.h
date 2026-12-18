#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

void manual_clock_init(void);
void manual_clock_mark_synced(void);
bool manual_clock_is_synced(void);
void manual_clock_persist(void);
time_t manual_clock_now(void);
void manual_clock_format(char *buffer, size_t buffer_size);
bool manual_clock_is_valid(void);
