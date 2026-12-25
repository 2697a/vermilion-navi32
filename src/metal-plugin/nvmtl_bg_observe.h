// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include <stdint.h>
static inline unsigned nx_sample_reason(uint32_t raw, uint32_t count){
    return raw>1 || count!=1;
}
