#ifndef XR_CAFE_RECOMP_TYPES_H
#define XR_CAFE_RECOMP_TYPES_H
/* Unique include name for generated projects. Quoted include deliberately
 * resolves beside this file, not beside a generated desktop header. */
#include "recomp_types.h"
#ifndef XR_CAFEOS_REGISTER_ABI
#error "CafeOS register ABI unavailable: a different recomp_types.h was included first"
#endif
#if XR_CAFEOS_REGISTER_ABI != 1
#error "Unsupported CafeOS register ABI version"
#endif
/* Generated code must use MEM_READ/WRITE for bus transactions; the legacy
 * MEM lvalues remain RAM-only for independent hand-written contracts. */
#define XR_CAFEOS_CHECKED_MEM_ABI 1
#endif
