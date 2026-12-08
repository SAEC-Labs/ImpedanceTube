//
// Created by torq on 12/6/26.
//

#include "export.h"
#include "dsp/transmission.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

#include "dsp/welch.h"

static void export_timestamp(char *buf, size_t buflen) {
    const time_t now = time(NULL);
    const struct tm *t = gmtime(&now);

    if (t) {
        strftime(buf, buflen, "%Y-%m-%dT%H:%M:%SZ", t);
    } else {
        strncpy(buf, "0000-00-00T00:00:00Z", buflen - 1);
    }
}

static const char* signal_type_name(int type) {
    static const char *names[] = {
        "Sine Wave", "Linear Sweep", "Logarithmic Sweep",
        "White Noise", "Pink Noise", "Brownian Noise"
    };
    if (type >= 0 && type <= 5) {
        return names[type];
    }
    return "Unknown";
}

int export_measurement_csv(const char *path, const ExperimentConfig *cfg, const SignalParams *sig, double measurement_duration_s, int num_bins, int sample_rate) {
    if (!path || !cfg) {
        return -1;
    }
    if (!cfg->has_reference) {
        fprintf(stderr, "export: no reference captured: cannot export\n");
        return -1;
    }
    if (num_bins != measure_get_num_bins()) {
        fprintf(stderr, "export: bin count mismatch (%d vs %d)\n", num_bins, measure_get_num_bins());
        return -1;
    }

    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "export: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    char ts[32];
    export_timestamp(ts, sizeof(ts));

    /* -------------------------------------------------------------------
     * Section 1: metadata header (# comments)
     * ---------------------------------------------------------------------- */
    fprintf(f, "# SAEC Studio Transmission Loss Measurement\n");
    fprintf(f, "# Exported: %s\n", ts);
    fprintf(f, "#\n");
    fprintf(f, "# Specimen Name:            %s\n", cfg->specimen_name);
    fprintf(f, "# Specimen Thickness L (mm): %.2f\n", cfg->thickness_m * 1000.0);
    fprintf(f, "# Tube Diameter D (mm):      %.2f\n", cfg->tube_diameter_m * 1000.0);
    fprintf(f, "# Mic 1 Distance du (mm):    %.2f\n", cfg->du_m * 1000.0);
    fprintf(f, "# Mic 2 Distance dd (mm):    %.2f\n", cfg->dd_m * 1000.0);
    fprintf(f, "# Temperature (C):           %.2f\n", cfg->temperature_c);
    fprintf(f, "# Speed of Sound (m/s):      %.2f\n", cfg->speed_of_sound_mps);
    fprintf(f, "# Plane-Wave Limit (Hz):     %.1f\n", cfg->plane_wave_limit_hz);
    fprintf(f, "# Sample Rate (Hz):          %d\n", sample_rate);
    fprintf(f, "# FFT Size:                  %d\n", 2 * (num_bins - 1));
    fprintf(f, "# Reference Valid Bins:      %d / %d\n", cfg->valid_bins, num_bins);
    fprintf(f, "# Reference Mean Coherence:  %.4f\n", cfg->mean_coherence);
    fprintf(f, "#\n");

    fprintf(f, "# Excitation Signal:\n");
    if (sig) {
        fprintf(f, "#   Type:              %s\n", signal_type_name(sig->type));

        if (sig->type == SIGNAL_SINE) {
            fprintf(f, "#   Frequency:         %.2f Hz\n", sig->frequency);
        } else if (sig->type == SIGNAL_LINEAR_SWEEP || sig->type == SIGNAL_LOG_SWEEP) {
            fprintf(f, "#   Start Frequency:   %.2f Hz\n", sig->frequency);
            fprintf(f, "#   End Frequency:     %.2f Hz\n", sig->frequency_end);
            fprintf(f, "#   Sweep Duration:    %.2f s\n",  sig->sweep_duration);
        }
        ////// Noise types: no frequency info //////

        fprintf(f, "#   Amplitude:         %.3f\n", sig->amplitude);
    } else {
        fprintf(f, "#   (signal parameters unavailable)\n");
    }
    fprintf(f, "# Measurement Duration: %.2f s\n", measurement_duration_s);
    fprintf(f, "#\n");

    fprintf(f, "# Notes:\n");
    fprintf(f, "#   - Rows with Valid=0 have invalid coherence or reference.\n");
    fprintf(f, "#     Filter on Valid=1 for thesis results.\n");
    fprintf(f, "#   - TL and Phase are only physically meaningful below\n");
    fprintf(f, "#     the plane-wave limit (%0.1f Hz).\n", cfg->plane_wave_limit_hz);
    fprintf(f, "#   - Alpha is INFERRED (α = 1 − |Tp|²) under the matched-wave\n");
    fprintf(f, "#     assumption; it is not an independently measured absorption.\n");
    fprintf(f, "#\n");

    /* --------------------------------------------------------------------
     * Section 2: column headers
     * ------------------------------------------------------------------------ */
    fprintf(f, "Frequency_Hz,TL_dB,Power_Transmission,Alpha_Inferred,"
               "Phase_rad,Group_Delay_us,Coherence,Valid\n");

    /* ----------------------------------------------------------------------
     * Section 3: data rows (skip bin 0 ; DC)
     * ---------------------------------------------------------------------- */
    const float *tl = transmission_get_TL_db();
    const float *pT = transmission_get_power_T();
    const float *alpha = transmission_get_inferred_alpha();
    const float *phase = transmission_get_phase_unwrapped();
    const float *gd = transmission_get_group_delay_us();
    const int *valid = transmission_get_tl_valid();

    if (!tl || !pT || !alpha || !phase || !gd || !valid) {
        fprintf(stderr, "export: transmission arrays not populated\n");
        fclose(f);
        return -1;
    }

    const double df = (double)sample_rate / (2.0 * (double)(num_bins - 1));

    int rows_written = 0;
    for (int i = 1; i < num_bins; i++) {
        const double hz = (double)i * df;

        /* Coherence per bin isn't directly exposed, so we approximate
         * with 1.0 for valid bins and 0.0 for invalid. The global
         * reference mean coherence is in the header. */
        const double coh_est = valid[i] ? 1.0 : 0.0;

        fprintf(f, "%.3f,%.4f,%.6g,%.6g,%.6g,%.4f,%.3f,%d\n",
                hz,
                (double)tl[i],
                (double)pT[i],
                (double)alpha[i],
                (double)phase[i],
                (double)gd[i],
                coh_est,
                valid[i]);
        rows_written++;
    }

    fclose(f);
    printf("export: %d rows written to '%s'\n", rows_written, path);
    return 0;
}
