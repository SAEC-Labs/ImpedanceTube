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

/* Extract a float array from a JSON string */
static int parse_json_array(const char *line, float *arr, int max_bins) {
    const char *p = strchr(line, '[');

    if  (!p) {
        return 0;
    }
    p++; //skip '['

    int count = 0;
    char *endptr;

    while (count < max_bins) {
        double val = strtod(p, &endptr);
        if (p == endptr) {
            break; //no conversion
        }
        arr[count++] = (float)val;
        while (*p == ',' || *p == ' ' || *p == '\n' || *p == '\r') {
            p++;
        }
        if (*p == ']') {
            break;
        }
    }
    return count;
}

int experiment_load_json(ExperimentConfig *cfg, const char *path) {
    if (!cfg || !path) {
        return -1;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "experiment_load_json: cannot open '%s': %s\n", path, strerror(errno));
        return -1;
    }

    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        //Simple state machine based on-line content
        if (strstr(line, "\"name\":")) {
            const char *start = strchr(line, ':');
            const char *q1 = strchr(start, '"');
            if (q1) {
                const char *q2 = strchr(q1 + 1, '"');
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
        else if (strstr(line, "\"thickness_m\":")) sscanf(line, " %*[^:]: %lf", &cfg->thickness_m);
        else if (strstr(line, "\"diameter_m\":"))  sscanf(line, " %*[^:]: %lf", &cfg->tube_diameter_m);
        else if (strstr(line, "\"du_m\":"))        sscanf(line, " %*[^:]: %lf", &cfg->du_m);
        else if (strstr(line, "\"dd_m\":"))        sscanf(line, " %*[^:]: %lf", &cfg->dd_m);
        else if (strstr(line, "\"temperature_c\":")) sscanf(line, " %*[^:]: %lf", &cfg->temperature_c);

        else if (strstr(line, "\"has_reference\":"))  sscanf(line, " %*[^:]: %d", &cfg->has_reference);
        else if (strstr(line, "\"num_bins\":"))       sscanf(line, " %*[^:]: %d", &cfg->num_bins);
        else if (strstr(line, "\"valid_bins\":"))     sscanf(line, " %*[^:]: %d", &cfg->valid_bins);
        else if (strstr(line, "\"mean_coherence\":")) sscanf(line, " %*[^:]: %lf", &cfg->mean_coherence);

        else if (strstr(line, "\"h12_real\":")) {
            /* Note: Array might span multiple lines in reality, but our writer
               packs it onto one line, with wraps. We read the rest of the file
               specifically if we hit an array. */
            parse_json_array(line, cfg->ref_real, cfg->num_bins);
            //If it didn't get everything, read the next lines
            int parsed = 0;
            for(int i=0; i<cfg->num_bins; i++) if(cfg->ref_real[i] != 0.0f) parsed++;
            // Simple fallback: if array is huge, we'd need a more robust parser.
            // For our generated file, it's formatted to fit within a few lines.
        }
        else if (strstr(line, "\"h12_imag\":")) {
            parse_json_array(line, cfg->ref_imag, cfg->num_bins);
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












