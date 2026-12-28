// SPDX-License-Identifier: MIT
#include "FLMHKeyboard.hpp"
#include "Provider.inc"
#ifdef KERNEL
#include "../abi/25G342/Module.hpp"
extern "C" {
KMOD_EXPLICIT_DECL(org.hacktion.FLMHKeyboard, "0.1.0", moduleStart, moduleStop)
}
#endif
