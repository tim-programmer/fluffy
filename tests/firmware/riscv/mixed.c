// SPDX-License-Identifier: Apache-2.0
// The benchmark that the Arm cores run too, with what it needs of a C library.
#include "../../../bench/firmware/mixed.c"

void* memset(void* to, int value, size_t size) {
  for (char* p = to; size != 0; --size) *p++ = (char)value;
  return to;
}

size_t strlen(const char* text) {
  const char* end = text;
  while (*end != 0) ++end;
  return (size_t)(end - text);
}

uint32_t trap(uint32_t cause, uint32_t pc);
uint32_t trap(uint32_t cause, uint32_t pc) {
  (void)cause;
  return pc;
}
