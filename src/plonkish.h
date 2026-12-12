/* PLONKish JSON printer (trustee-plonkish v1, BN254 Fr), S6b U6.
 * `langc build PROG --plonkish OUT`. */
#ifndef LANG_PLONKISH_H
#define LANG_PLONKISH_H

#include <stdio.h>

#include "cir.h"

/* Writes every circuit and witness of PROG in trustee-plonkish v1 JSON format
 * to OUT. Returns 1 on success, or 0 after recording a diagnostic in DIAG. */
int plonkish_write(const CirProgram *prog, FILE *out, Diag *diag);

#endif
