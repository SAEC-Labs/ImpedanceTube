//
// Created by torq on 12/10/26.
//

/**
 * Brownian (Red) noise generator
 *
 * Uses a leaky integrator to prevent DC drift.
 * y[n] = alpha * y[n-1] + w[n]
 * where alpha is close to 1 (0.99) to keep it stable over long durations.
 *
 * NOTE: This alpha is not the inferred absorptance alpha
 */

#include "brownian_noise.h"
#include <stdint.h>

static struct {
    uint64_t rng_state;
    float state; //integrator state
    float amplitude;
    int initialized;
} bn_state = {0};

void brownian_noise_init(const SignalParams *params) {
    if (!params || !params->is_active) {
        bn_state.initialized = 0;
        return;
    }

    bn_state.rng_state = 0x123456789ABCDEF0ULL;
    bn_state.state = 0.0f;
    bn_state.amplitude = params->amplitude;
    bn_state.initialized = 1;
}

float brownian_noise_generate_sample(uint64_t sample_index) {
    (void)sample_index;
    if (!bn_state.initialized) {
        return 0.0f;
    }

    //white
    const float white = uniform_signed(&bn_state.rng_state);

    //Leaky integrator (alpha = 0.99)
    bn_state.state = 0.99f * bn_state.state + white;

    //Scale down to prevent clipping (integrator amplifies low freq)
    return bn_state.amplitude * bn_state.state * 0.05f;
}

void brownian_noise_reset(void) {
    bn_state.rng_state = 0;
    bn_state.state = 0.0f;
    bn_state.amplitude = 0.0f;
    bn_state.initialized = 0;
}
