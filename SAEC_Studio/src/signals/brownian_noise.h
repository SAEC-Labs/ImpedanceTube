//
// Created by torq on 12/10/26.
//

#ifndef SAEC_STUDIO_BROWNIAN_NOISE_H
#define SAEC_STUDIO_BROWNIAN_NOISE_H

#include "signals.h"

void brownian_noise_init(const SignalParams *params);
float brownian_noise_generate_sample(uint64_t sample_index);
void brownian_noise_reset(void);

#endif //SAEC_STUDIO_BROWNIAN_NOISE_H
