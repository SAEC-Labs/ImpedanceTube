//
// Created by torq on 11/29/26.
//

/**
 * Experiment metadata and JSON persistence
 *
 * Manages the physical setup parameters (tube geometry, environment)
 * and the acoustic reference. Computes derived acoustic properties.
 */

#ifndef SAEC_STUDIO_EXPERIMENT_H
#define SAEC_STUDIO_EXPERIMENT_H

#include <stdint.h>

typedef struct {
    char specimen_name[128];
    double thickness_m; //L
    double tube_diameter_m; //internal D
    double du_m; //upstream mic distance to sample
    double dd_m; //downstream
    double temperature_c;

    //derived
    double speed_of_sound_mps;
    double plane_wave_limit_hz;

    //reference H12 data
    int has_reference;
    int num_bins;
    int valid_bins;
    double mean_coherence;
    float *ref_real;
    float *ref_imag;
} ExperimentConfig;

void experiment_init(ExperimentConfig *cfg, int num_bins);
void experiment_free(ExperimentConfig *cfg);

/* Update derived math based on temp and params */
void experiment_update_derived(ExperimentConfig *cfg);

/* JSON persistence */
int experiment_save_json(const ExperimentConfig *cfg, const char *path);
int experiment_load_json(ExperimentConfig *cfg, const char *path);

//selftest
void experiment_selftest(void);


#endif //SAEC_STUDIO_EXPERIMENT_H
