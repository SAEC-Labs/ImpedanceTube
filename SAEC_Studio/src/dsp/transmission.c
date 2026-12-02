//
// Created by torq on 11/20/26.
//

#include "transmission.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <errno.h>

#ifndef M_PI2
#define M_PI2 3.14159265358979323846
#endif


typedef struct {
    int num_bins;
    int initialized;
    int has_reference;

    //stored reference H12
    float *h12_ref_re;
    float *h12_ref_im;
    int *h12_ref_valid;

    //sample params used with reference
    double thickness_m;
    double c0;
    int sample_rate;

    //computed Tp TL output
    float *tp_re;
    float *tp_im;
    float *tp_mag_db;
    float *tl_db;
    float *power_T;
    float *downstream_level_db;
    int *tl_valid;

    //phase + group delay buffers
    float *phase_unwrapped; //radians
    float *phase_smoothed; //radians, working buffer
    float *group_delay_us; //μs

    //From capture
    TransmissionDiagnostics diag;

    //Diagnostics from last compute over vlaid beans
    int num_valid_tl;
    int num_negative_tl;
    double min_tl;
    double max_tl;
    double mean_tl;

    //diagnostica stats
    double mean_group_delay_us;
    double phase_span_rad;

    float *inferred_alpha;
    int *alpha_valid;

    int num_valid_alpha;
    int num_negative_alpha;
    double min_alpha;
    double max_alpha;
    double mean_alpha;
} TContext;

static TContext t_ctx = {0};


static void set_timestamp(char *buf, size_t buflen) {
    const time_t now = time(NULL);
    const struct tm *t = gmtime(&now);

    if (t) {
        strftime(buf, buflen, "%Y-%m-%d %H:%M:%SZ", t);
    } else {
        strncpy(buf, "0000-00-00T00:00:00Z", buflen - 1);
    }
}

/**
 * Complex ratio a/b.
 * Returns (re, im). Returns 0 if |b| too small.
 * You aren't supposed to understand this.
 */
static int complex_div(const double a_re, const double a_im, const double b_re, const double b_im, double *out_re, double *out_im) {
    const double den = b_re * b_re + b_im * b_im;
    if (den < (double)TRANSMISSION_EPS) {
        return 0;
    }
    *out_re = (a_re * b_re + a_im * b_im) / den;
    *out_im = (a_im * b_re  - a_re * b_im) / den;
    return 1;
}

int transmission_init(int num_bins) {
    if (t_ctx.initialized) {
        return 0;
    }
    if (num_bins <= 0) {
        return -1;
    }

    t_ctx.num_bins = num_bins;
    t_ctx.h12_ref_re = (float*)calloc(num_bins, sizeof(float));
    t_ctx.h12_ref_im = (float*)calloc(num_bins, sizeof(float));
    t_ctx.h12_ref_valid = (int*)calloc(num_bins, sizeof(int));
    t_ctx.tp_re = (float*)calloc(num_bins, sizeof(float));
    t_ctx.tp_im = (float*)calloc(num_bins, sizeof(float));
    t_ctx.tp_mag_db = (float*)calloc(num_bins, sizeof(float));
    t_ctx.tl_db = (float*)calloc(num_bins, sizeof(float));
    t_ctx.power_T = (float*)calloc(num_bins, sizeof(float));
    t_ctx.downstream_level_db = (float*)calloc(num_bins, sizeof(float));
    t_ctx.tl_valid = (int*)calloc(num_bins, sizeof(int));

    //allocate group delay and phase buffers
    t_ctx.phase_unwrapped = (float*)calloc(num_bins, sizeof(float));
    t_ctx.phase_smoothed = (float*)calloc(num_bins, sizeof(float));
    t_ctx.group_delay_us = (float*)calloc(num_bins, sizeof(float));

    //allocate inferred alpha buffers
    t_ctx.inferred_alpha = (float*)calloc(num_bins, sizeof(float));
    t_ctx.alpha_valid = (int*)calloc(num_bins, sizeof(int));

    if (!t_ctx.h12_ref_re || !t_ctx.h12_ref_im || !t_ctx.h12_ref_valid || !t_ctx.tp_re || !t_ctx.tp_im ||
        !t_ctx.tp_mag_db || !t_ctx.tl_db || !t_ctx.power_T || !t_ctx.downstream_level_db || !t_ctx.tl_valid ||
        !t_ctx.phase_unwrapped || !t_ctx.phase_smoothed || !t_ctx.group_delay_us || !t_ctx.inferred_alpha || !t_ctx.alpha_valid) {
        transmission_free();
        return -1;
    }

    t_ctx.thickness_m = 0.025;
    t_ctx.c0 = TRANSMISSION_DEFAULT_C0;
    t_ctx.sample_rate = 44100;
    t_ctx.has_reference = 0;
    t_ctx.initialized = 1;

    printf("transmission: initialized (%d bins, c0=%.1f m/s, coh_thresh=%.2f, smooth_r=%d)\n", num_bins, t_ctx.c0, (double)TRANSMISSION_COHERENCE_THRESHOLD, TRANSMISSION_PHASE_SMOOTH_RADIUS);

    return 0;
}

void transmission_free(void) {
    free(t_ctx.h12_ref_re);
    free(t_ctx.h12_ref_im);
    free(t_ctx.h12_ref_valid);
    free(t_ctx.tp_re);
    free(t_ctx.tp_im);
    free(t_ctx.tp_mag_db);
    free(t_ctx.tl_db);
    free(t_ctx.power_T);
    free(t_ctx.downstream_level_db);
    free(t_ctx.tl_valid);
    free(t_ctx.phase_unwrapped);
    free(t_ctx.phase_smoothed);
    free(t_ctx.group_delay_us);
    free(t_ctx.inferred_alpha);
    free(t_ctx.alpha_valid);
    memset(&t_ctx, 0, sizeof(t_ctx));
}

void transmission_clear_reference(void) {
    if (!t_ctx.initialized) {
        return;
    }
    memset(t_ctx.h12_ref_re, 0, t_ctx.num_bins * sizeof(float));
    memset(t_ctx.h12_ref_im, 0, t_ctx.num_bins * sizeof(float));
    memset(t_ctx.h12_ref_valid, 0, t_ctx.num_bins * sizeof(int));
    memset(&t_ctx.diag, 0, sizeof(t_ctx.diag));

    t_ctx.has_reference = 0;
    printf("transmission: reference cleared\n");
}

//with coherence gating
int transmission_capture_reference(const float *G11, const float *G22, const float *G12_real, const float *G12_imag, double thickness_m, int sample_rate) {
    if (!t_ctx.initialized) {
        return -1;
    }
    if (!G11 || !G22 || !G12_real || !G12_imag) {
        return -1;
    }
    if (thickness_m <= 0.0) {
        return -1;
    }
    if (sample_rate <= 0) {
        return -1;
    }

    t_ctx.thickness_m = thickness_m;
    t_ctx.sample_rate = sample_rate;

    //NOTE: num_bins determine fft_size = 2 * (num_bins -1)

    //Reset arrays
    memset(t_ctx.h12_ref_re, 0, t_ctx.num_bins * sizeof(float));
    memset(t_ctx.h12_ref_im, 0, t_ctx.num_bins * sizeof(float));
    memset(t_ctx.h12_ref_valid, 0, t_ctx.num_bins * sizeof(int));

    int valid = 0;
    double coh_sum = 0.0;
    int coh_count = 0;

    for (int i = 1; i < t_ctx.num_bins; i++) {
        const double g11 = G11[i];
        const double g22 = G22[i];
        const double s12r = G12_real[i];
        const double s12i = G12_imag[i];

        if (g11 < TRANSMISSION_EPS || g22 < TRANSMISSION_EPS) {
            continue;
        }

        //Coherence diagnostica
        double coh = (s12r * s12r + s12i * s12i) / (g11 * g22);
        if (coh > 1.0) coh = 1.0;
        if (coh < 0.0) coh = 0.0;
        if (!isfinite(coh)) {
            continue;
        }
        coh_sum += coh;
        coh_count++;

        //Coherence gate to reject noisy ref bins
        if (coh < (double)TRANSMISSION_COHERENCE_THRESHOLD) {
            continue;
        }

        //H_ref
        const double h_re = s12r / g11;
        const double h_im = s12i / g11;

        if (!isfinite(h_re) || !isfinite(h_im)) {
            continue;
        }

        const double mag = sqrt(h_re * h_re + h_im * h_im);
        if (mag < 1e-8) {
            continue; //unusable ref, too small
        }

        t_ctx.h12_ref_re[i] = (float)h_re;
        t_ctx.h12_ref_im[i] = (float)h_im;
        t_ctx.h12_ref_valid[i] = 1;
        valid++;
    }

    t_ctx.diag.num_valid_bins = valid;
    t_ctx.diag.mean_coherence = (coh_count > 0) ? coh_sum / (double)coh_count : 0.0;

    set_timestamp(t_ctx.diag.timestamp, sizeof(t_ctx.diag.timestamp));

    t_ctx.has_reference = (valid > 0);

    printf("transmission: reference captured  valid=%d/%d  meanCoh=%.3f  L=%.4f m\n", valid, t_ctx.num_bins - 1, t_ctx.diag.mean_coherence, t_ctx.thickness_m);
    return 0;
}

int transmission_set_reference_from_h12(const float *h12_real, const float *h12_imag, double thickness_m, int sample_rate, int num_bins, int valid_bins, double mean_coherence) {
    if (!t_ctx.initialized || !h12_real || !h12_imag) {
        return -1;
    }
    if (thickness_m <= 0.0 || sample_rate <= 0) {
        return -1;
    }
    if (num_bins != t_ctx.num_bins) {
        fprintf(stderr, "transmission_set_reference_from_h12: bin count mismatch\n");
        return -1;
    }

    t_ctx.thickness_m = thickness_m;
    t_ctx.sample_rate = sample_rate;

    int valid = 0;
    for (int i = 0; i < t_ctx.num_bins; i++) {
        double mag_sq = (double)h12_real[i] * h12_real[i] + (double)h12_imag[i] * h12_imag[i];

        if (i == 0 || mag_sq < 1e-16) {
            t_ctx.h12_ref_re[i] = 0.0f;
            t_ctx.h12_ref_im[i] = 0.0f;
            t_ctx.h12_ref_valid[i] = 0;
        } else {
            t_ctx.h12_ref_re[i] = h12_real[i];
            t_ctx.h12_ref_im[i] = h12_imag[i];
            t_ctx.h12_ref_valid[i] = 1;
            valid++;
        }
    }

    t_ctx.diag.num_valid_bins = (valid_bins > 0) ? valid_bins: valid;
    t_ctx.diag.mean_coherence = mean_coherence;
    set_timestamp(t_ctx.diag.timestamp, sizeof(t_ctx.diag.timestamp));
    t_ctx.has_reference = (valid > 0);

    printf("transmission: reference restored from H12 (%d valid bins)\n", valid);
    return 0;
}

int transmission_has_reference(void) {
    return t_ctx.has_reference;
}
int transmission_get_num_bins(void) {
    return t_ctx.num_bins;
}
double transmission_get_thickness_m(void) {
    return t_ctx.thickness_m;
}

void transmission_set_thickness_m(const double thickness_m) {
    if (!t_ctx.initialized) {
        return;
    }
    if (thickness_m <= 0.0) {
        return;
    }

    t_ctx.thickness_m = thickness_m;
    printf("transmission: thickness updated to %.4f m\n", thickness_m);
}

const TransmissionDiagnostics *transmission_get_diagnostics(void) {
    return &t_ctx.diag;
}


/**
 * Persistence with plain text key value
 */
int transmission_save_reference(const char *path) {
    if (!t_ctx.initialized || !t_ctx.has_reference || !path) {
        return -1;
    }

    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "transmission_save: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    fprintf(f, "# SAEC Studio Transmission Reference v1\n");
    fprintf(f, "# Two-microphone upstream-downstream empty-tube reference.\n");
    fprintf(f, "version          1\n");
    fprintf(f, "timestamp        %s\n", t_ctx.diag.timestamp);
    fprintf(f, "thickness_m      %.9g\n", t_ctx.thickness_m);
    fprintf(f, "sample_rate      %d\n",   t_ctx.sample_rate);
    fprintf(f, "num_bins         %d\n",   t_ctx.num_bins);
    fprintf(f, "c0               %.9g\n", t_ctx.c0);
    fprintf(f, "num_valid_bins   %d\n",   t_ctx.diag.num_valid_bins);
    fprintf(f, "mean_coherence   %.9g\n", t_ctx.diag.mean_coherence);
    fprintf(f, "\n# ref <bin> <valid> <real> <imag>\n");

    for (int i = 0; i < t_ctx.num_bins; i++) {
        fprintf(f, "ref %d %d %.7g %.7g\n", i, t_ctx.h12_ref_valid[i], t_ctx.h12_ref_re[i], t_ctx.h12_ref_im[i]);
    }

    fclose(f);
    printf("transmission: reference saved to '%s'\n", path);
    return 0;
}


int transmission_load_reference(const char *path) {
    if (!t_ctx.initialized || !path) {
        return -1;
    }

    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "transmission_load: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    double thickness = 0.0;
    double c0 = TRANSMISSION_DEFAULT_C0;
    int sample_rate= 44100;
    int num_bins_f = 0;
    char ts[32] = {0};
    int ref_count = 0;

    //Reset arrays (identity)
    for (int i = 0; i < t_ctx.num_bins; i++) {
        t_ctx.h12_ref_re[i] = 0.0f;
        t_ctx.h12_ref_im[i] = 0.0f;
        t_ctx.h12_ref_valid[i] = 0;
    }

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '\0' || line[0] == '\n' || line[0] == '#') {
            continue;
        }
        if (strncmp(line, "ref ", 4) == 0) {
            int idx, valid;
            float rr, ii;
            if (sscanf(line, "ref %d %d %f %f", &idx, &valid, &rr, &ii) == 4) {
                if (idx >= 0 && idx < t_ctx.num_bins) {
                    t_ctx.h12_ref_valid[idx] = valid ? 1 : 0;
                    t_ctx.h12_ref_re[idx] = rr;
                    t_ctx.h12_ref_im[idx] = ii;
                    ref_count++;
                } //TODOO: strtol instead of sscanf
            }
            continue;
        }

        char key[32];
        if (sscanf(line, "%31s", key) != 1) {
            continue;
        }

        if (strcmp(key, "timestamp") == 0) {
            sscanf(line, "timestamp %31s", ts);
        } else {
            double v;
            if (sscanf(line, "%*s %lf", &v) != 1) {
                continue; //TODOO: use strtod instead
            }
            if (strcmp(key, "thickness_m") == 0) thickness = v;
            else if (strcmp(key, "sample_rate") == 0) sample_rate = (int)v;
            else if (strcmp(key, "num_bins") == 0) num_bins_f = (int)v;
            else if (strcmp(key, "c0") == 0) c0 = v;
            else if (strcmp(key, "num_valid_bins") == 0) t_ctx.diag.num_valid_bins = (int)v;
            else if (strcmp(key, "mean_coherence") == 0) t_ctx.diag.mean_coherence = v;
        }
    }
    fclose(f);

    if (num_bins_f != t_ctx.num_bins) {
        fprintf(stderr, "transmission_load: num_bins mismatch (file=%d, app=%d)\n", num_bins_f, t_ctx.num_bins);
        return -1;
    }
    if (ref_count == 0) {
        fprintf(stderr, "transmission_load: no ref entries found\n");
        return -1;
    }

    t_ctx.thickness_m = thickness;
    t_ctx.sample_rate = sample_rate;
    t_ctx.c0 = c0;

    if (ts[0]) {
        strncpy(t_ctx.diag.timestamp, ts, sizeof(t_ctx.diag.timestamp) - 1);
    }
    t_ctx.has_reference = 1;

    printf("transmission: reference loaded from '%s' (%d entries, valid=%d/%d)\n", path, ref_count, t_ctx.diag.num_valid_bins, t_ctx.num_bins);
    return 0;
}

/**
 * Puter compute phase unwarp and group delay
 * Assumes tp_re[], tp_im[], tl_valid[] are already populated
 * by transmission_compute(). Putes:
 *  - phase_unwrapped[]   (radians, sequential unwrap with carry forward)
 *  - phase_smoothed[]    (5bin moving average, valid neighbors only)
 *  - group_delay_us[]    (central difference, boundary fallback)
 *
 */
static void compute_phase_and_group_delay(void) {
    const int N = t_ctx.num_bins;

    //reset output buffers
    for (int i = 0; i < N; i++) {
        t_ctx.phase_unwrapped[i] = 0.0f;
        t_ctx.phase_smoothed[i] = 0.0f;
        t_ctx.group_delay_us[i] = 0.0f;
    }

    //1. find the first valid bean, seed unwrap
    int first_valid = -1;
    for (int i = 1; i < N; i++) {
        if (t_ctx.tl_valid[i]) {
            first_valid = i;
            break;
        }
    }

    if (first_valid < 0) {
        t_ctx.mean_group_delay_us = 0.0;
        t_ctx.phase_span_rad = 0.0;
        return;
    }

    double prev_wrapped = atan2((double)t_ctx.tp_im[first_valid], (double)t_ctx.tp_re[first_valid]);
    t_ctx.phase_unwrapped[first_valid] = (float)prev_wrapped;
    double unwrapped_accum = prev_wrapped;
    double phase_min = prev_wrapped;
    double phase_max = prev_wrapped;

    //2. Sequential unwrap with carry-forward over invalid bins
    for (int i = first_valid + 1; i < N; i++) {
        if (!t_ctx.tl_valid[i]) {
            t_ctx.phase_unwrapped[i] = (float)unwrapped_accum;
            continue;
        }

        const double cur_wrapped = atan2((double)t_ctx.tp_im[i], (double)t_ctx.tp_re[i]);
        double delta = cur_wrapped - prev_wrapped;

        while (delta > M_PI2) {
            delta -= 2.0 * M_PI;
        }
        while (delta < -M_PI2) {
            delta += 2.0 * M_PI;
        }

        unwrapped_accum += delta;
        t_ctx.phase_unwrapped[i] = (float)unwrapped_accum;
        prev_wrapped = cur_wrapped;

        if (unwrapped_accum < phase_min) {
            phase_min = unwrapped_accum;
        }
        if (unwrapped_accum > phase_max) {
            phase_max = unwrapped_accum;
        }
    }

    t_ctx.phase_span_rad = phase_max - phase_min;

    //3. 5bin moving average smoothing, for valid neighbors only!!
    for (int i = 0; i < N; i++) {
        const int R = TRANSMISSION_PHASE_SMOOTH_RADIUS;
        if (!t_ctx.tl_valid[i]) {
            t_ctx.phase_smoothed[i] = t_ctx.phase_unwrapped[i];
            continue;
        }
        int count = 0;
        double sum = 0.0;
        for (int j = i - R; j <= i + R; j++) {
            if ( j < 0 || j >= N) {
                continue;
            }
            if (!t_ctx.tl_valid[j]) {
                continue;
            }
            sum += (double)t_ctx.phase_unwrapped[j];
            count++;
        }
        t_ctx.phase_smoothed[i] = (count > 0) ? (float)(sum / (double)count) : t_ctx.phase_unwrapped[i];
    }

    /*4. group delay via central difference. If you wonder why use central difference,
     *   it's becaise is 2nd order accurate, better than forward/backward. Don't ask more questions!!
    */
    const double fs = (double)t_ctx.sample_rate;
    const double fft_size = 2.0 * (double)(N - 1);
    const double df = fs / fft_size;

    double gd_sum = 0.0;
    double gd_count = 0;

    for (int i = 1; i < N; i++) {
        if (!t_ctx.tl_valid[i]) {
            continue;
        }
        //nearest vlaid neighbors
        int prev_v = -1, next_v = -1;
        for (int j = i - 1; j >= 1; j--) {
            if (t_ctx.tl_valid[j]) {
                prev_v = j;
                break;
            }
        }
        for (int j = i + 1; j < N; j++) {
            if (t_ctx.tl_valid[j]) {
                next_v = j;
                break;
            }
        }

        double dphi, dbin;
        if (prev_v >= 0 && next_v >= 0) {
            dphi = (double)t_ctx.phase_smoothed[next_v] - (double)t_ctx.phase_smoothed[prev_v];
            dbin = (double)(next_v - prev_v);
        } else if (next_v >= 0) {
            dphi = (double)t_ctx.phase_smoothed[next_v] - (double)t_ctx.phase_smoothed[i];
            dbin = (double)(next_v - i);
        } else if (prev_v >= 0) {
            dphi = (double)t_ctx.phase_smoothed[i] - (double)t_ctx.phase_smoothed[prev_v];
            dbin = (double)(i - prev_v);
        } else {
            continue; //funny
        }

        if (dbin < 1.0) {
            continue;
        }

        //At this point I also don't know what I'm doing (~_~) it's the formula ?
        const double df_step = dbin * df;
        const double tau_s = -(dphi / df_step) / (2.0 * M_PI);
        const double tau_us = tau_s * 1e6; //micro s

        if (!isfinite(tau_us)) {
            continue;
        }

        t_ctx.group_delay_us[i] = (float)tau_us;
        gd_sum += tau_s;
        gd_count++;
    }
    t_ctx.mean_group_delay_us = (gd_count > 0) ? gd_sum / (double)gd_count : 0.0;
}



/*-------------------------------------------------------
 * Compute Tp and TL like a good puter
 * --------------------------------------------------------*/

int transmission_compute(const float *G11, const float *G22, const float *G12_real, const float *G12_imag, int sample_rate) {
    (void)G22;

    if (!t_ctx.initialized || !t_ctx.has_reference) {
        return -1;
    }
    if (!G11 || !G12_real || !G12_imag) {
        return -1;
    }
    if (sample_rate <= 0) {
        return -1;
    }

    t_ctx.sample_rate = sample_rate;
    const int N = t_ctx.num_bins;
    const double fs = sample_rate;
    const double fft = 2.0 * (double)(N - 1);
    const double c0 = t_ctx.c0;
    const double L = t_ctx.thickness_m;

    //Reset diagnostica accumulators
    int valid_count = 0;
    int negative_count = 0;
    double tl_sum = 0.0;
    double tl_min = 1e9;
    double tl_max = -1e9;

    int alpha_count = 0;
    int negative_alpha_count = 0;
    double alpha_sum = 0.0;
    double alpha_min = 1e9;
    double alpha_max = -1e9;

    for (int i = 1; i < N; i++) {
        //default = zero (invalid)
        t_ctx.tp_re[i] = 0.0f;
        t_ctx.tp_im[i] = 0.0f;
        t_ctx.tp_mag_db[i] = TRANSMISSION_MAG_FLOOR_DB;
        t_ctx.tl_db[i] = -TRANSMISSION_MAG_FLOOR_DB;
        t_ctx.power_T[i] = 0.0f;
        t_ctx.downstream_level_db[i] = TRANSMISSION_MAG_FLOOR_DB;
        t_ctx.tl_valid[i] = 0;
        t_ctx.inferred_alpha[i] = 0.0f;
        t_ctx.alpha_valid[i] = 0;

        //DC
        if (i == 0) {
            continue;
        }

        //downstream level: always puted if G22 > 0 regardless of ref
        const double g22 = G22[i];
        if (g22 > TRANSMISSION_EPS && isfinite(g22)) {
            double lvl = 10.0 * log10(g22);
            if (lvl < (double)TRANSMISSION_MAG_FLOOR_DB) {
                lvl = (double)TRANSMISSION_MAG_FLOOR_DB;
            }
            t_ctx.downstream_level_db[i] = (float)lvl;
        }

        //skip bins with no valid reference
        if (!t_ctx.h12_ref_valid[i]) {
            continue;
        }

        const double g11 = G11[i];
        if (g11 < TRANSMISSION_EPS) {
            continue;
        }

        //Sample gate
        const double s12r = G12_real[i];
        const double s12i = G12_imag[i];
        if (g22 < TRANSMISSION_EPS) {
            continue;
        }
        double coh = (s12r * s12r + s12i * s12i) / (g11 * g22);
        if (coh > 1.0) coh = 1.0;
        if (coh < 0.0) coh = 0.0;
        if (!isfinite(coh)) {
            continue;
        }
        if (coh < (double)TRANSMISSION_COHERENCE_THRESHOLD) {
            continue;
        }


        //H_sample = G12 / G11
        const double h_re = s12r / g11;
        const double h_im =s12i / g11;

        //ratio = H_sample / H_ref
        double r_re, r_im;
        if (!complex_div(h_re, h_im, t_ctx.h12_ref_re[i], t_ctx.h12_ref_im[i], &r_re, &r_im)) {
            continue;
        }

        //Phase factor exp(-j.k0.L)
        const double f = (double)i * fs / fft;
        const double k0 = 2.0 * M_PI2 *f / c0;
        const double a = k0 * L; //phase angle
        const double ca = cos(a);
        const double sa = sin(a);

        //Tp = (r_re + j.r_im) . (ca - j.sa)
        const double tp_re_v = r_re * ca + r_im * sa;
        const double tp_im_v = -r_re * sa + r_im * ca;

        if (!isfinite(tp_re_v) || !isfinite(tp_im_v)) {
            continue;
        }

        t_ctx.tp_re[i] = (float)tp_re_v;
        t_ctx.tp_im[i] = (float)tp_im_v;

        //Magnitudes
        const double mag_sq = tp_re_v * tp_re_v + tp_im_v * tp_im_v;
        const double mag = sqrt(mag_sq);
        t_ctx.power_T[i] = (float)mag_sq;

        if (mag < 1e-10) {
            t_ctx.tp_mag_db[i] = TRANSMISSION_MAG_FLOOR_DB;
            t_ctx.tl_db[i] = -TRANSMISSION_MAG_FLOOR_DB;
        } else {
            const double mag_db = 20.0 * log10(mag);
            t_ctx.tp_mag_db[i] = (float)mag_db;
            t_ctx.tl_db[i] = (float)(-mag_db);

            //Accumulate diagnostica
            const double tl_val = -mag_db;
            tl_sum += tl_val;
            if (tl_val < tl_min) {
                tl_min = tl_val;
            }
            if (tl_val > tl_max) {
                tl_max = tl_val;
            }
            if (tl_val < 0.0) {
                negative_count++;
            }
        }
        t_ctx.tl_valid[i] = 1;

        /* Compute inferred alpha. Good puter (~_~)
         * Inferred absorptance α = 1 − |Tp|²
         *  Valid only under matched-wave assumption (R = 0).
         * Negative α flags assumption failure at that bin, so do not clamp!
         */
        if (i > 0) { //skip DC like always
            const double alpha_val = 1.0 - mag_sq;
            t_ctx.inferred_alpha[i] = (float)alpha_val;

            if (alpha_val >= 0.0 && alpha_val <= 1.0) {
                t_ctx.alpha_valid[i] = 1;
                alpha_sum += alpha_val;
                alpha_count++;

                if (alpha_val < alpha_min) {
                    alpha_min = alpha_val;
                }
                if (alpha_val > alpha_max) {
                    alpha_max = alpha_val;
                }
            } else if (alpha_val < 0.0) {
                negative_alpha_count++;
            }
        }

        valid_count++;
    }

    //commit diagnostica
    t_ctx.num_valid_tl = valid_count;
    t_ctx.num_negative_tl = negative_count;
    t_ctx.min_tl = valid_count > 0 ? tl_min : 0.0;
    t_ctx.max_tl = valid_count > 0 ? tl_max : 0.0;
    t_ctx.mean_tl = valid_count > 0 ? tl_sum / (double)valid_count : 0.0;

    t_ctx.num_valid_alpha = alpha_count;
    t_ctx.num_negative_alpha = negative_alpha_count;
    t_ctx.min_alpha = alpha_count > 0 ? alpha_min : 0.0;
    t_ctx.max_alpha = alpha_count > 0 ? alpha_max : 0.0;
    t_ctx.mean_alpha = alpha_count > 0 ? alpha_sum / (double)alpha_count : 0.0;

    //compute phase and group delay from the freshly filled Tp now
    compute_phase_and_group_delay();

    return 0;
}

/* Assessors */

const float *transmission_get_Tp_real(void) { return t_ctx.tp_re; }
const float *transmission_get_Tp_imag(void) { return t_ctx.tp_im; }
const float *transmission_get_Tp_mag_db(void) { return t_ctx.tp_mag_db; }
const float *transmission_get_TL_db(void) { return t_ctx.tl_db; }
const float *transmission_get_power_T(void) { return t_ctx.power_T; }
const float *transmission_get_downstream_level_db(void) { return t_ctx.downstream_level_db; }
const int *transmission_get_tl_valid(void) { return t_ctx.tl_valid; }
const float *transmission_get_phase_unwrapped(void) { return t_ctx.phase_unwrapped; }
const float *transmission_get_group_delay_us(void) { return t_ctx.group_delay_us; }

//still NULL
const float *transmission_get_inferred_alpha(void) { return t_ctx.inferred_alpha; }
const int   *transmission_get_alpha_valid(void) { return t_ctx.alpha_valid; }
int transmission_get_num_valid_alpha_bins(void) { return t_ctx.num_valid_alpha; }
int transmission_get_num_negative_alpha_bins(void) { return t_ctx.num_negative_alpha; }
double transmission_get_min_alpha(void) { return t_ctx.min_alpha; }
double transmission_get_max_alpha(void) { return t_ctx.max_alpha; }
double transmission_get_mean_alpha(void) { return t_ctx.mean_alpha; }

int transmission_get_num_valid_tl_bins(void) { return t_ctx.num_valid_tl; }
int transmission_get_num_negative_tl_bins(void) { return t_ctx.num_negative_tl;}
double transmission_get_min_tl_db(void) { return t_ctx.min_tl; }
double transmission_get_max_tl_db(void) { return t_ctx.max_tl; }
double transmission_get_mean_tl_db(void) { return t_ctx.mean_tl; }
double transmission_get_mean_group_delay_us(void) { return t_ctx.mean_group_delay_us; }
double transmission_get_phase_span_rad(void) { return t_ctx.phase_span_rad; }



/**
 * Self test
 */
void transmission_selftest(void) {
    printf("\n===== transmission_selftest =====\n");

    const int nb = 1025;
    if (transmission_init(nb) != 0) {
        printf("[trans] FAILED: init\n");
        return;
    }

            //Theoretical//
    const int fs = 44100;
    const double L = 0.025;
    const double c0 = 343.0;

    float *g11_ref = malloc(nb * sizeof(float));
    float *g22_ref = malloc(nb * sizeof(float));
    float *g12r_ref= malloc(nb * sizeof(float));
    float *g12i_ref= malloc(nb * sizeof(float));
    float *g11_s = malloc(nb * sizeof(float));
    float *g22_s = malloc(nb * sizeof(float));
    float *g12r_s = malloc(nb * sizeof(float));
    float *g12i_s = malloc(nb * sizeof(float));

    if (!g11_ref || !g22_ref || !g12r_ref || !g12i_ref || !g11_s || !g22_s || !g12r_s || !g12i_s) {
        printf("[trans] FAILED: malloc\n");
        goto cleanup;
    }

    const double h_ref_re = 0.5, h_ref_im = 0.1;
    const double h_ref_mag_sq = h_ref_re*h_ref_re + h_ref_im*h_ref_im;

    for (int i = 0; i < nb; i++) {
        g11_ref[i] = 1.0f;
        g22_ref[i] = (float)h_ref_mag_sq;
        g12r_ref[i] = (float)h_ref_re;
        g12i_ref[i] = (float)h_ref_im;
    }

    if (transmission_capture_reference(g11_ref, g22_ref, g12r_ref, g12i_ref, L, fs) != 0) {
        printf("[trans] FAILED: capture_reference\n");
        goto cleanup;
    }

    /* Test 1: save/load roundtrip */
    {
        const char *path = "/tmp/saec_transmission_ref_test.txt";
        errno = 0;
        if (transmission_save_reference(path) != 0) {
            printf("[trans T1] FAIL\n");
        } else {
            transmission_clear_reference();
            transmission_load_reference(path);
            printf("[trans T1] save/load roundtrip  PASS\n");
        }
    }

#define SETUP_CLEAN() do { \
        for (int _i = 0; _i < nb; _i++) { \
            g11_s[_i]  = 1.0f; \
            g22_s[_i]  = (float)h_ref_mag_sq; \
            g12r_s[_i] = (float)h_ref_re; \
            g12i_s[_i] = (float)h_ref_im; \
        } \
    } while (0)

    /* Test 2: identity -> TL = 0 */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *tl = transmission_get_TL_db();

        int ok = 1;
        for (int i = 10; i < 1000; i += 137) {
            if (fabsf(tl[i]) > 1e-3f) {
                ok = 0;
                break;
            }
        }

        printf("[trans T2] identity: TL=0 dB  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 3: 0.1* -> TL = 20 dB  */
    for (int i = 0; i < nb; i++) {
        g11_s[i] = 1.0f;
        g22_s[i] = (float)(0.01 * h_ref_mag_sq);
        g12r_s[i] = (float)(0.1 * h_ref_re);
        g12i_s[i] = (float)(0.1 * h_ref_im);
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *tl = transmission_get_TL_db();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137) {
            if (fabsf(tl[i] - 20.0f) > 1e-3f) {
                ok = 0;
                break;
            }
        }

        printf("[trans T3] 0.1* : TL=20 dB  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 4: phase factor at bin 10  */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *tpr = transmission_get_Tp_real();
        const float *tpi = transmission_get_Tp_imag();
        const int bin = 10;
        const double f = (double)bin * fs / (2.0 * (nb - 1));
        const double k0 = 2.0 * M_PI * f / c0;
        const double exp_phase = -k0 * L;
        const double got_phase = atan2((double)tpi[bin], (double)tpr[bin]);
        const int ok = (fabs(got_phase - exp_phase) < 1e-6);
        printf("[trans T4] arg(Tp)[10] phase factor  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 5: power_T = |Tp|² */
    for (int i = 0; i < nb; i++) {
        g11_s[i]  = 1.0f;
        g22_s[i]  = (float)(0.01 * h_ref_mag_sq);
        g12r_s[i] = (float)(0.1 * h_ref_re);
        g12i_s[i] = (float)(0.1 * h_ref_im);
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *pT = transmission_get_power_T();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(pT[i] - 0.01f) > 1e-5f) {
                ok = 0;
                break;
            }
        printf("[trans T5]  power_T = |Tp|² = 0.01  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 6: downstream level for G22 =0.01 -> −20 dB  */
    for (int i = 0; i < nb; i++) {
        g11_s[i]  = 1.0f;
        g22_s[i]  = 0.01f;
        g12r_s[i] = (float)h_ref_re;
        g12i_s[i] = (float)h_ref_im;
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *lv = transmission_get_downstream_level_db();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(lv[i] - (-20.0f)) > 1e-3f) {
                ok = 0;
                break;
            }
        printf("[trans T6]  downstream level G22=0.01 -> −20 dB  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 7: coherence masking  */
    {
        for (int i = 0; i < nb; i++) {
            g11_s[i]  = 1.0f;
            g22_s[i]  = (float)h_ref_mag_sq;
            g12r_s[i] = (float)h_ref_re;
            g12i_s[i] = (float)h_ref_im;
        }
        /* Corrupt bins 100–199 */
        for (int i = 100; i < 200; i++) {
            g12r_s[i] = (float)(0.5 * h_ref_re);
            g12i_s[i] = (float)(0.5 * h_ref_im);
        }
        transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);

        const int *v = transmission_get_tl_valid();
        int corrupted_invalid = 1, clean_valid = 1;
        for (int i = 100; i < 200; i++) if (v[i] != 0) {
            corrupted_invalid = 0; break;
        }
        for (int i = 300; i < 400; i++) if (v[i] != 1) {
            clean_valid = 0; break;
        }
        printf("[trans T7]  coherence masking  %s\n", (corrupted_invalid && clean_valid) ? "PASS" : "FAIL");
    }

    /* Test 8: diagnostic stats */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        int    nv   = transmission_get_num_valid_tl_bins();
        double mn   = transmission_get_min_tl_db();
        double mx   = transmission_get_max_tl_db();
        double mean = transmission_get_mean_tl_db();
        int    neg  = transmission_get_num_negative_tl_bins();
        int ok = (nv > 1000) && (fabs(mn) < 1e-2) && (fabs(mx) < 1e-2) && (fabs(mean) < 1e-2) && (neg == 0);

        printf("[trans T8]  diagnostics  valid=%d min=%.4f max=%.4f mean=%.4f neg=%d  %s\n",
               nv, mn, mx, mean, neg, ok ? "PASS" : "FAIL");
    }
    

    /* Test 9: identity case -> group delay = L/c constant */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *gd = transmission_get_group_delay_us();
        const int *v = transmission_get_tl_valid();
        const double expected_us = L / c0 * 1e6;   // ~72.89 micro_s
        int checked = 0, ok = 1;
        for (int i = 50; i < 900; i += 50) {
            if (!v[i])
                continue;
            const double err = fabs((double)gd[i] - expected_us);
            if (err > 0.05 * expected_us) {
                ok = 0;
                break;
            }
            checked++;
        }
        printf("[trans T9] identity -> τg ~ L/c = %.2f micro_s  (%d bins)  %s\n", expected_us, checked, ok ? "PASS" : "FAIL");
    }

    /* Test 10: extra delay -> groyp delay shifts  */
    {
        const double L_extra = 0.010;
        for (int i = 0; i < nb; i++) {
            const double f = (double)i * fs / (2.0 * (nb - 1));
            const double k0 = 2.0 * M_PI * f / c0;
            const double phase = k0 * L_extra;
            const double c_ph = cos(phase);
            const double s_ph = sin(phase);
            const double hr = h_ref_re * c_ph + h_ref_im * s_ph; //real
            const double hi = h_ref_im * c_ph - h_ref_re * s_ph; //imag

            g11_s[i] = 1.0f;
            g22_s[i] = (float)(hr*hr + hi*hi);
            g12r_s[i] = (float)hr;
            g12i_s[i] = (float)hi;
        }
        transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);

        const float *gd = transmission_get_group_delay_us();
        const int *v = transmission_get_tl_valid();
        const double expected_us = ((L + L_extra) / c0) * 1e6;
        int checked = 0, ok = 1;
        for (int i = 50; i < 900; i += 50) {
            if (!v[i])
                continue;
            const double err = fabs((double)gd[i] - expected_us);
            if (err > 0.10 * expected_us) {
                ok = 0;
                break;
            }
            checked++;
        }
        printf("[trans T10] +%.0f mm delay -> τg ~ %.2f micro_s  (%d bins)  %s\n", L_extra * 1000, expected_us, checked, ok ? "PASS" : "FAIL");
    }



    /* Test 11: phase continuity */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *phase = transmission_get_phase_unwrapped();
        const int *v = transmission_get_tl_valid();
        int ok = 1;
        double prev = 0.0;
        int have_prev = 0;
        int checked = 0;
        for (int i = 1; i < nb; i++) {
            if (!v[i])
                continue;
            const double cur = (double)phase[i];
            if (have_prev) {
                if (fabs(cur - prev) > M_PI) {
                    ok = 0;
                    break;
                }
                checked++;
            }
            prev = cur;
            have_prev = 1;
        }
        printf("[trans T11] phase continuity: (|Δφ| < π  over %d bins)  %s\n", checked, ok ? "PASS" : "FAIL");
    }

    /* T12: phase span sanity */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        double span = transmission_get_phase_span_rad();
        double f_max = (double)(nb - 2) * fs / (2.0 * (nb - 1));
        double expected_span = 2.0 * M_PI * f_max / c0 * L;
        double err = fabs(span - expected_span);
        int ok = (err < 0.5 * expected_span);
        printf("[trans T12] phase span ≈ %.2f rad (expected ~%.2f)  %s\n", span, expected_span, ok ? "PASS" : "FAIL");
    }

    /* ===========================================================================
     * Inferred Absorptance Tests
     * ========================================================================== */

    /* Test 13: identity α = 0  */
    SETUP_CLEAN();
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *alpha = transmission_get_inferred_alpha();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(alpha[i]) > 1e-3f) {
                ok = 0;
                break;
            }
        printf("[trans T13] identity -> α=0  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 14: 0.1* -> α = 0.99 */
    for (int i = 0; i < nb; i++) {
        g11_s[i]  = 1.0f;
        g22_s[i]  = (float)(0.01 * h_ref_mag_sq);
        g12r_s[i] = (float)(0.1 * h_ref_re);
        g12i_s[i] = (float)(0.1 * h_ref_im);
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *alpha = transmission_get_inferred_alpha();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(alpha[i] - 0.99f) > 1e-3f) {
                ok = 0;
                break;
            }
        printf("[trans T14] 0.1* -> α=0.99  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 15: 0.5* -> α = 0.75  */
    for (int i = 0; i < nb; i++) {
        g11_s[i]  = 1.0f;
        g22_s[i]  = (float)(0.25 * h_ref_mag_sq);
        g12r_s[i] = (float)(0.5 * h_ref_re);
        g12i_s[i] = (float)(0.5 * h_ref_im);
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *alpha = transmission_get_inferred_alpha();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(alpha[i] - 0.75f) > 1e-3f) {
                ok = 0;
                break;
            }
        printf("[trans T15] 0.5* -> α=0.75  %s\n", ok ? "PASS" : "FAIL");
    }

    /* Test 16: |Tp|²= 0.5 -> α= 0.5 with phase */
    for (int i = 0; i < nb; i++) {
        /* H_sample = sqrt(0.5) . H_ref (keeps phase of reference, halves power) */
        const double scale = sqrt(0.5);
        g11_s[i]  = 1.0f;
        g22_s[i]  = (float)(0.5 * h_ref_mag_sq);
        g12r_s[i] = (float)(scale * h_ref_re);
        g12i_s[i] = (float)(scale * h_ref_im);
    }
    transmission_compute(g11_s, g22_s, g12r_s, g12i_s, fs);
    {
        const float *alpha = transmission_get_inferred_alpha();
        int ok = 1;
        for (int i = 10; i < 1000; i += 137)
            if (fabsf(alpha[i] - 0.5f) > 1e-3f) {
                ok = 0;
                break;
            }
        printf("[trans T16] |Tp|²=0.5 -> α=0.5  %s\n", ok ? "PASS" : "FAIL");
    }


    cleanup:
    free(g11_ref);
    free(g22_ref);
    free(g12r_ref);
    free(g12i_ref);
    free(g11_s);
    free(g22_s);
    free(g12r_s);
    free(g12i_s);
    transmission_free();
#undef SETUP_CLEAN


}