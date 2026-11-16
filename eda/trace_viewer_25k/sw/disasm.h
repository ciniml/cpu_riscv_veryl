#ifndef VIEWER_DISASM_H
#define VIEWER_DISASM_H
#include <stdint.h>
// Disassemble one instruction (32-bit if (w & 3) == 3, else the low 16 bits).
// Writes a NUL-terminated string to out (>= 48 bytes), returns its length.
int disasm(uint32_t w, uint32_t pc, char *out);
#endif
