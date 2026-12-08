//
// Created by torq on 11/29/26.
//

#include "experiment.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <time.h>

void experiment_init(ExperimentConfig *cfg, int num_bins) {
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(ExperimentConfig));
    strncpy(cfg->specimen_name, "Default_Sample", sizeof(cfg->specimen_name) - 1);

    cfg->thickness_m = 0.025;
    cfg->tube_diameter_m = 0.100;
    cfg->du_m = 0.150;
    cfg->dd_m = 0.150;
    cfg->temperature_c = 20.0;
    cfg->num_bins = num_bins;
    cfg->ref_real = (float*)calloc(num_bins, sizeof(float));
    cfg->ref_imag = (float*)calloc(num_bins, sizeof(float));

    experiment_update_derived(cfg);
}

void experiment_free(ExperimentConfig *cfg) {
    if (!cfg) {
        return;
    }
    free(cfg->ref_real);
    free(cfg->ref_imag);
    memset(cfg, 0, sizeof(ExperimentConfig));
}

void experiment_update_derived(ExperimentConfig *cfg) {
    if (!cfg) {
        return;
    }

    //speed of sound: c = 331.3 + 0.606 * T(°C)
    cfg->speed_of_sound_mps = 331.3 + 0.606 * cfg->temperature_c;

    //plane wave limit: f_max = 0.586 * c / D (if D > 0)
    if (cfg->tube_diameter_m > 0.0) {
        cfg->plane_wave_limit_hz = 0.586 * cfg->speed_of_sound_mps / cfg->tube_diameter_m;
    } else {
        cfg->plane_wave_limit_hz = 0.0;
    }
}

/* --------------------------------------------------------------------------------
 * JSON Persistence
 * Using our own JSON serializer/deserializer to avoid external deps
 * call it madness.
 * --------------------------------------------------------------------------------
 */

static void set_timestamp(char *buf, size_t buflen) {
    const time_t now = time(NULL);
    const struct tm *t = gmtime(&now);
    if (t) {
        strftime(buf, buflen, "%Y-%m-%dT%H:%M:%SZ", t);
    } else {
        strncpy(buf, "0000-00-00T00:00:00Z", buflen - 1);
    }
}

int experiment_save_json(const ExperimentConfig *cfg, const char *path) {
    if (!cfg || !path) {
        return -1;
    }

    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "experiment_save_json: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    char timestamp[32];
    set_timestamp(timestamp, sizeof(timestamp));

    fprintf(f, "{\n");
    fprintf(f, "  \"version\": 1,\n");
    fprintf(f, "  \"timestamp\": \"%s\",\n", timestamp);
    fprintf(f, "  \"specimen\": {\n");
    fprintf(f, "    \"name\": \"%s\",\n", cfg->specimen_name);
    fprintf(f, "    \"thickness_m\": %.6f\n", cfg->thickness_m);
    fprintf(f, "  },\n");
    fprintf(f, "  \"tube_geometry\": {\n");
    fprintf(f, "    \"diameter_m\": %.6f,\n", cfg->tube_diameter_m);
    fprintf(f, "    \"du_m\": %.6f,\n", cfg->du_m);
    fprintf(f, "    \"dd_m\": %.6f\n", cfg->dd_m);
    fprintf(f, "  },\n");
    fprintf(f, "  \"environment\": {\n");
    fprintf(f, "    \"temperature_c\": %.2f,\n", cfg->temperature_c);
    fprintf(f, "    \"speed_of_sound\": %.3f,\n", cfg->speed_of_sound_mps);
    fprintf(f, "    \"plane_wave_limit_hz\": %.1f\n", cfg->plane_wave_limit_hz);
    fprintf(f, "  },\n");

    fprintf(f, "  \"reference\": {\n");
    fprintf(f, "    \"has_reference\": %d,\n", cfg->has_reference);
    fprintf(f, "    \"num_bins\": %d,\n", cfg->num_bins);
    fprintf(f, "    \"valid_bins\": %d,\n", cfg->valid_bins);
    fprintf(f, "    \"mean_coherence\": %.4f,\n", cfg->mean_coherence);

    //Write real array
    fprintf(f, "    \"h12_real\": [");
    for (int i = 0; i < cfg->num_bins; i++) {
        fprintf(f, "%.7g%s", cfg->ref_real[i], (i < cfg->num_bins - 1) ? ", " : "");
        if (i > 0 && i % 20 == 0 && i < cfg->num_bins - 1) {
            fprintf(f, "\n      ");
        }
    }
    fprintf(f, "],\n");

    //Write imag array
    fprintf(f, "    \"h12_imag\": [");
    for (int i = 0; i < cfg->num_bins; i++) {
        fprintf(f, "%.7g%s", cfg->ref_imag[i], (i < cfg->num_bins - 1) ? ", " : "");
        if (i > 0 && i % 20 == 0 && i < cfg->num_bins - 1) {
            fprintf(f, "\n      ");
        }
    }
    fprintf(f, "]\n");

    fprintf(f, "  }\n");
    fprintf(f, "}\n");

    fclose(f);
    printf("experiment: saved to '%s'\n", path);
    return 0;
}

/* Parse floats starting from pointer p until ']' or end of buffer.
 * Skips whitespace, commas, and newlines. Stops cleanly at ']'.
 */
static int parse_floats_from_ptr(const char *p, float *arr, int max_bins)
{
    int count = 0;
    char *endptr;
    while (count < max_bins && p && *p) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t') {
            p++;
        }
        if (*p == ']' || *p == '\0') {
            break;
        }
        double val = strtod(p, &endptr);
        if (p == endptr) {
            break; //no valid number
        }
        arr[count++] = (float)val;
        p = endptr;
    }
    return count;
}

int experiment_load_json(ExperimentConfig *cfg, const char *path)
{
    if (!cfg || !path) {
        return -1;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "experiment_load_json: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    //Zero existing buffers in case caller reused the struct
    for (int i = 0; i < cfg->num_bins; i++) {
        cfg->ref_real[i] = 0.0f;
        cfg->ref_imag[i] = 0.0f;
    }

    char line[4096];

    //State machine: 0 = not in array, 1 = h12_real, 2 = h12_imag
    int array_mode = 0;
    int loaded_count = 0;

    while (fgets(line, sizeof(line), f)) {
        //Mid-array: keep reading floats until ']'
        if (array_mode == 1) {
            int remaining = cfg->num_bins - loaded_count;
            if (remaining > 0) {
                loaded_count += parse_floats_from_ptr( line, cfg->ref_real + loaded_count, remaining);
            }
            if (strchr(line, ']')) array_mode = 0;
            continue;
        }
        if (array_mode == 2) {
            int remaining = cfg->num_bins - loaded_count;
            if (remaining > 0) {
                loaded_count += parse_floats_from_ptr( line, cfg->ref_imag + loaded_count, remaining);
            }
            if (strchr(line, ']')) array_mode = 0;
            continue;
        }

        //Standard key value parsing
        if (strstr(line, "\"name\":")) {
            char *start = strchr(line, ':');
            char *q1 = strchr(start, '"');
            if (q1) {
                char *q2 = strchr(q1 + 1, '"');
                if (q2) {
                    int len = q2 - (q1 + 1);
                    if (len >= (int)sizeof(cfg->specimen_name)) {
                        len = sizeof(cfg->specimen_name) - 1;
                    }
                    strncpy(cfg->specimen_name, q1 + 1, len);
                    cfg->specimen_name[len] = '\0';
                }
            }
        }
        else if (strstr(line, "\"thickness_m\":"))   sscanf(line, " %*[^:]: %lf", &cfg->thickness_m);
        else if (strstr(line, "\"diameter_m\":"))    sscanf(line, " %*[^:]: %lf", &cfg->tube_diameter_m);
        else if (strstr(line, "\"du_m\":"))          sscanf(line, " %*[^:]: %lf", &cfg->du_m);
        else if (strstr(line, "\"dd_m\":"))          sscanf(line, " %*[^:]: %lf", &cfg->dd_m);
        else if (strstr(line, "\"temperature_c\":")) sscanf(line, " %*[^:]: %lf", &cfg->temperature_c);

        else if (strstr(line, "\"has_reference\":"))  sscanf(line, " %*[^:]: %d", &cfg->has_reference);
        else if (strstr(line, "\"num_bins\":")) {
            int nb = 0;
            if (sscanf(line, " %*[^:]: %d", &nb) == 1 && nb > 0 && nb != cfg->num_bins) {
                //Defensive: reallocate if file declares a different bin count
                free(cfg->ref_real);
                free(cfg->ref_imag);
                cfg->num_bins = nb;
                cfg->ref_real = (float*)calloc(nb, sizeof(float));
                cfg->ref_imag = (float*)calloc(nb, sizeof(float));
            }
        }
        else if (strstr(line, "\"valid_bins\":"))     sscanf(line, " %*[^:]: %d", &cfg->valid_bins);
        else if (strstr(line, "\"mean_coherence\":")) sscanf(line, " %*[^:]: %lf", &cfg->mean_coherence);

        //Array start
        else if (strstr(line, "\"h12_real\":")) {
            array_mode = 1;
            loaded_count = 0;
            const char *p = strchr(line, '[');
            if (p) {
                p++;
                loaded_count = parse_floats_from_ptr(p, cfg->ref_real, cfg->num_bins);
            }
            if (strchr(p ? p : line, ']')) {
                array_mode = 0;
            }
        }
        else if (strstr(line, "\"h12_imag\":")) {
            array_mode = 2;
            loaded_count = 0;
            const char *p = strchr(line, '[');
            if (p) {
                p++;
                loaded_count = parse_floats_from_ptr(p, cfg->ref_imag, cfg->num_bins);
            }
            if (strchr(p ? p : line, ']')) {
                array_mode = 0;
            }
        }
    }
    fclose(f);

    experiment_update_derived(cfg);
    printf("experiment: loaded from '%s'\n", path);
    return 0;
}

/**
 * Selftest
 */
void experiment_selftest(void) {
    printf("\n===== experiment_selftest =====\n");
    ExperimentConfig cfg_out, cfg_in;

    experiment_init(&cfg_out, 1025);

    strncpy(cfg_out.specimen_name, "Test_Specimen_A", sizeof(cfg_out.specimen_name) - 1);
    cfg_out.thickness_m = 0.033;
    cfg_out.tube_diameter_m = 0.114;
    cfg_out.temperature_c = 24.5;

    experiment_update_derived(&cfg_out);

    cfg_out.has_reference = 1;
    cfg_out.valid_bins = 1000;
    cfg_out.mean_coherence = 0.987;

    //Fill a few bins with dummy data
    for (int i = 0; i < 1025; i++) {
        cfg_out.ref_real[i] = (float)i * 0.1f;
        cfg_out.ref_imag[i] = (float)i * -0.05f;
    }

    const char *test_path = "/tmp/saec_experiment_test.json";
    const int save_rc = experiment_save_json(&cfg_out, test_path);

    experiment_init(&cfg_in, 1025);
    const int load_rc = experiment_load_json(&cfg_in, test_path);

    int pass = 1;
    if (save_rc != 0 || load_rc != 0) pass = 0;
    if (strcmp(cfg_out.specimen_name, cfg_in.specimen_name) != 0) pass = 0;
    if (fabs(cfg_out.thickness_m - cfg_in.thickness_m) > 1e-5) pass = 0;
    if (fabs(cfg_out.temperature_c - cfg_in.temperature_c) > 1e-5) pass = 0;
    if (fabs(cfg_out.speed_of_sound_mps - cfg_in.speed_of_sound_mps) > 1e-5) pass = 0;
    if (cfg_out.has_reference != cfg_in.has_reference) pass = 0;
    if (fabsf(cfg_out.ref_real[100] - cfg_in.ref_real[100]) > 1e-5) pass = 0;
    if (fabsf(cfg_out.ref_imag[500] - cfg_in.ref_imag[500]) > 1e-5) pass = 0;

    printf("[exp T1] save/load roundtrip: %s\n", pass ? "PASS" : "FAIL");
    if (!pass) {
        printf("  name: %s vs %s\n", cfg_out.specimen_name, cfg_in.specimen_name);
        printf("  thick: %.4f vs %.4f\n", cfg_out.thickness_m, cfg_in.thickness_m);
        printf("  ref[100]: %.4f vs %.4f\n", cfg_out.ref_real[100], cfg_in.ref_real[100]);
    }

    experiment_free(&cfg_out);
    experiment_free(&cfg_in);
    printf("===== experiment_selftest complete =====\n\n");
}












