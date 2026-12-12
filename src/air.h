/* AIR JSON printer (trustee-air v1, Goldilocks F_p), S6b U6.
 * `langc build PROG --air OUT`. */
#ifndef LANG_AIR_H
#define LANG_AIR_H

#include <stdio.h>

#include "cir.h"

/* Writes every circuit and witness of PROG in trustee-air v1 JSON format to
 * OUT. Returns 1 on success, or 0 after recording a diagnostic in DIAG. */
int air_write(const CirProgram *prog, FILE *out, Diag *diag);

#endif
