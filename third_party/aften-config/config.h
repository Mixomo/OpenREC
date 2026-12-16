/* Hand-written configuration for building Aften 0.0.8 as aften.dll with MSVC (x64 and x86).
 * Aften's own CMake files need CMake 2.4 behaviour, so OpenRec builds libaften directly.
 * Portable C build: the 2007 SIMD paths are left out; Windows threads are used. */
#ifndef AFTEN_OPENREC_CONFIG_H
#define AFTEN_OPENREC_CONFIG_H

#define HAVE_WINDOWS_THREADS 1
#define MAX_NUM_THREADS 32
#define HAVE_INTTYPES_H 1

#endif
