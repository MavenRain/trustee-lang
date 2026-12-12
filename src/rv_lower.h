#ifndef TRUSTEE_RV_LOWER_H
#define TRUSTEE_RV_LOWER_H

#include "front/core.h"
#include "ir.h"

/* Lower the scalar entries of a checked program. The result lives in
   m->arena. Return 0 on success, or 1 with a diagnostic and an empty out. */
int rv_lower_program(Machine *m, IrProgram *out);

#endif
