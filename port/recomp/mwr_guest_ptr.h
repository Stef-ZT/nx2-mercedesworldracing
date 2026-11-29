// MWR_P(a): guest address -> host address for pointers the platform layer hands on, where guest 0 must stay a null
// pointer (MWR_G maps 0 to the guest block's first byte). Generated code never needs it.
#pragma once
#include "mwr_recomp.h"
#ifndef MWR_P
#define MWR_P(a) ((uint32_t)(a) ? MWR_G(a) : (uintptr_t)0)
#endif
