// SPDX-License-Identifier: Apache-2.0
// Exits with code 42, after using enough of the C library to exercise most instructions.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int compare(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }

int main(void) {
  int values[] = {5, -3, 9, 0, 7, -8};
  char text[64];
  qsort(values, 6, sizeof values[0], compare);
  for (int i = 1; i < 6; ++i) {
    if (values[i - 1] > values[i]) return 1;
  }
  snprintf(text, sizeof text, "%d/%u/%s/%.3f", values[0], 1000000007u / 13u, "ok", 22.0 / 7.0);
  if (strcmp(text, "-8/76923077/ok/3.143") != 0) return 2;
  printf("hello from fluffy: %s\n", text);
  return 42;
}
