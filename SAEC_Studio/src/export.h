//
// Created by torq on 12/6/26.
//

#ifndef SAEC_STUDIO_EXPORT_H
#define SAEC_STUDIO_EXPORT_H

#include "experiment.h"
#include "signals/signals.h"

/**
 * Export current transmission results and experiment metadata to a CSV file.
 *
 * The file contains:
 *   1. A metadata header (lines beginning with '#') ; specimen info,
 *      tube geometry, environment, reference quality.
 *   2. A column header row.
 *   3. One row per frequency bin (from bin 1 upward ; DC excluded).
 *
 * @param path          Output file path
 * @param cfg           Experiment metadata (must have has_reference == 1)
 * @param sig           Signal used for experiment
 * @param measurement_duration_s
 * @param num_bins      Number of frequency bins (typically MEASURE_NUM_BINS)
 * @param sample_rate   Sample rate in Hz
 * @return 0 on success, -1 on error.
 */
int export_measurement_csv(const char *path, const ExperimentConfig *cfg, const SignalParams *sig, double measurement_duration_s, int num_bins, int sample_rate);

#endif //SAEC_STUDIO_EXPORT_H
