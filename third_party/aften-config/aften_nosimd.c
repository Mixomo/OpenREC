/* Aften 0.0.8 calls apply_simd_restrictions() from aften_encode_init() even when it is built without
 * its x86/PPC SIMD modules, which are the only ones defining it. OpenRec builds the portable C
 * encoder, so there are no SIMD paths to restrict. (Part of OpenRec's build of Aften, LGPL-2.1.) */
#include "aften-types.h"

void apply_simd_restrictions(AftenSimdInstructions *simd_instructions)
{
    (void)simd_instructions;
}
