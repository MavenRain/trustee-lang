#ifndef TRUSTEE_RISCV_H
#define TRUSTEE_RISCV_H

#include "front/base.h"
#include "ir.h"

/* A scalar code fragment in host words. Entry positions are word indices.
   Supply a checked argument vector at x21 (index, then arguments) and an
   aligned sp. All paths restore sp and fall through with the result in a0.
   The caller supplies the continuation after the last word. */
typedef struct {
  uint32_t *words;
  size_t count;
  size_t *entries;
  size_t entry_count;
} RvText;

/* Return 0 and transfer ownership to out, or return 1 with an empty out.
   Release a successful result before using the same output again. */
int rv_write_text(const IrProgram *program, RvText *out, Diag *diag);
void rv_text_free(RvText *text);

/* Write one static RV64IM ELF to a caller-owned binary stream.
   Return 0 on success, 1 on refusal before output or 2 on IO_WRITE.
   A failed stream can contain partial data. Discard it on error. */
int rv_write_elf(const IrProgram *program, FILE *out, Diag *diag);

#endif
