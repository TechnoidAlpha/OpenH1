/*
BENCHMARK_READ.H

The saved benchmark's small, bounded reader for the last-run comparison.
*/

#ifndef BENCHMARK_READ_H
#define BENCHMARK_READ_H

#include "report.h"

int benchmark_read_scenario(char const *text, char *out, unsigned long size);
int benchmark_read_measure(char const *text, struct report_measure *measure);

#endif
