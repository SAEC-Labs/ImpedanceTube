/**
 * gui.c – GTK4 GUI with GtkBuilder and Cairo for 2D plots
 *
 * Uses a .ui file to define the window layout. Widgets are accessed by name
 * and connected to signal handlers.
 */

#include "gui.h"
#include "config.h"
#include "dsp/dsp.h"
#include "audio.h"
#include <gtk/gtk.h>
#include <cairo.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <portaudio.h>

#include "dsp/analyzer.h"
#include "dsp/welch.h"
#include "dsp/transmission.h"
#include "experiment.h"
#include "export.h"
#include "plot_axes.h"

//channel detection modes
#define CHANNEL_MODE_UNKNOWN 0
#define CHANNEL_MODE_MONO 1
#define CHANNEL_MODE_STEREO 2

/* Maximum number of frames read from the ring buffer per GUI tick.
 * Must be ≥ (SAMPLE_RATE / tick_rate) to keep up with the audio thread.
 * With tick = 25 ms (40 Hz), we need ≥ 1103 frames; so we read 4096 (~_~) */
#define GUI_MAX_READ_FRAMES  (2 * MEASURE_FFT_SIZE)   //4096

//GUI state struct
typedef struct {
    GtkApplication *app;
    GtkStringList *device_model;
    GtkWidget *window;
    GtkWidget *waveform_area_ch1;
    GtkWidget *waveform_area_ch2;
    GtkWidget *spectrum_area_ch1;
    GtkWidget *spectrum_area_ch2;
    GtkWidget *h12_area;
    GtkWidget *coherence_area;
    GtkWidget *waveform_col2; //for hide/show
    GtkWidget *spectrum_col2; //for hide/show
    GtkWidget *status_label;
    GtkWidget *device_combo;
    GtkWidget *signal_type_combo;
    GtkWidget *edit_signal_button;
    GtkWidget *generate_button;
    GtkWidget *measure_button;
    GtkWidget *cancel_button;
    GtkWidget *start_stop_button;
    GtkWidget *rescan_button; //Ronald wanted this so much
    GtkWidget *tl_area;
    GtkWidget *alpha_area;
    GtkWidget *phase_area;
    GtkWidget *group_delay_area;
    GtkWidget *transmission_results_label;
    GtkWidget *diagnostics_results_label;
    GtkBuilder *builder;
    RingBuffer *rb;

    //experiment config
    ExperimentConfig *experiment;

    //setup dialog widgets
    GtkWidget *setup_button;
    GtkWidget *setup_dialog;
    GtkWidget *setup_name_entry;
    GtkWidget *setup_thickness_spin;
    GtkWidget *setup_diameter_spin;
    GtkWidget *setup_du_spin;
    GtkWidget *setup_dd_spin;
    GtkWidget *setup_temp_spin;
    GtkWidget *setup_speed_label;
    GtkWidget *setup_fmax_label;
    GtkWidget *setup_progress;
    GtkWidget *setup_status_label;
    GtkWidget *setup_complete_button;
    GtkWidget *setup_save_button;
    GtkWidget *setup_cancel_button;
    GtkWidget *export_button;

    //buffers
    float *interleaved_buffer;
    float *deinterleaved_ch1;
    float *deinterleaved_ch2;
    float *waveform_buffer_ch1;//FFT_SIZE floats
    float *waveform_buffer_ch2;
    float *spectrum_buffer_ch1; //FFT_SIZE/2 floats
    float *spectrum_buffer_ch2;

    int fft_size;
    int num_freq_bins;
    int measure_num_bins;
    int waveform_frames;

    //measurement state
    int measurement_active;
    int measurement_complete;
    uint64_t target_segments;
    float target_duration_s;
    SignalParams measured_signal; //snapshot of signal at measurement start

    //Stream state
    int is_streaming;
    int channel_mode; //detected input mode
    int reference_loaded; //cached transmission_has_reference
    int setup_capturing_ref; //active measurement is a ref capture

    //signal params
    SignalParams signal_params;
} GUIState;


static void populate_device_combo(GUIState *state);

/*-------------------------------------------------
 * channel mode heplers
 * -------------------------------------------------
 */

static const char* channel_mode_name(int mode)
{
    switch (mode) {
        case CHANNEL_MODE_MONO: return "Mono";
        case CHANNEL_MODE_STEREO: return "Stereo";
        default: return "...";
    }
}

/* show/hide second channel's plots in Mono mode (working with pc only) */
static void apply_channel_mode(const GUIState *state)
{
    const gboolean show_ch2 = (state->channel_mode == CHANNEL_MODE_STEREO);

    if (state->waveform_col2) {
        gtk_widget_set_visible(state->waveform_col2, show_ch2);
    }
    if (state->spectrum_col2) {
        gtk_widget_set_visible(state->spectrum_col2, show_ch2);
    }
}

/* rebuild the status label from current state */
static void refresh_status(const GUIState *state)
{
    static const char *type_names[] = {
        "Sine", "Linear Sweep", "Logarithmic Sweep",
        "White Noise", "Pink Noise", "Brownian Noise"
    };

    const char *mode = channel_mode_name(state->channel_mode);
    const char *signal_str = (state->signal_params.is_active) ? type_names[state->signal_params.type] : "None";

    char status[512];
    snprintf(status, sizeof(status),
             "Device: %s [%s]  |  Signal: %s  |  Rate: %d Hz  |  FFT: %d  |  %s",
             audio_get_device_name(), mode, signal_str,
             SAMPLE_RATE, state->fft_size,
             state->is_streaming ? "Running" : "Stopped");
    gtk_label_set_text(GTK_LABEL(state->status_label), status);
}


//check if device name contains "pulse" (linux)
static int is_pulse_device(const char *name)
{
    if (name == NULL) return 0;
    return (strstr(name, "pulse") != NULL || strstr(name, "pulse") != NULL);
}

//update dialog labels and visibility based on signal type
static void update_dialog_visibility(const GUIState *state)
{
    const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(state->signal_type_combo));
    const char *type_names[] = {
        "Sine Wave",
        "Linear Sweep",
        "Logarithmic Sweep",
        "White Noise",
        "Pink Noise",
        "Brownian Noise"
    };

    GtkWidget *label = GTK_WIDGET(gtk_builder_get_object(state->builder, "dialog_signal_type_label"));

    char markup[256];
    snprintf(markup, sizeof(markup), "Signal Type: <span weight=\"bold\">%s</span>", type_names[selected]);

    gtk_label_set_markup(GTK_LABEL(label), markup);//ui file needs to provide a plaintext placeholder

    //show/hide params boxes
    GtkWidget *sine_box = GTK_WIDGET(gtk_builder_get_object(state->builder, "sine_params_box"));
    GtkWidget *sweep_box = GTK_WIDGET(gtk_builder_get_object(state->builder, "sweep_params_box"));
    GtkWidget *noise_box = GTK_WIDGET(gtk_builder_get_object(state->builder, "noise_params_box"));
    GtkWidget *future_box = GTK_WIDGET(gtk_builder_get_object(state->builder, "future_params_box"));

    gtk_widget_set_visible(sine_box, selected == 0);
    gtk_widget_set_visible(sweep_box, selected == 1 || selected == 2); //linear sweep & log sweep share same params box
    gtk_widget_set_visible(noise_box, selected >= 3 && selected <= 5); //All noise types
    gtk_widget_set_visible(future_box, FALSE);
}

static void show_signal_dialog(const GUIState *state)
{
    GtkWidget *dialog = GTK_WIDGET(gtk_builder_get_object(state->builder, "signal_params_dialog"));

    if (dialog == NULL) {
        g_printerr("ERROR: dialog is NULL in show_signal_dialog()\n");
        return;
    }

    //set transient parent to prevent focus issues
    gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(state->window));

    update_dialog_visibility(state);

    //ensure buttons are visible
    gtk_widget_set_visible(state->generate_button, TRUE);
    gtk_widget_set_visible(state->cancel_button, TRUE);

    //show dialog
    gtk_widget_set_visible(dialog, TRUE);
    gtk_window_present(GTK_WINDOW(dialog));
}


//dialog management (hide/show instead of destroy)
static gboolean on_dialog_closed(GtkWindow *dialog, gpointer user_data)
{
    (void) user_data;
    gtk_widget_set_visible(GTK_WIDGET(dialog), FALSE);

    return GDK_EVENT_STOP; //prevent default destruction
}

static void on_dialog_generate(const GtkButton *button, gpointer user_data) {
    (void) button;
    GUIState *state = user_data;
    GtkBuilder *builder = state->builder;
    const guint signal_type = gtk_drop_down_get_selected(GTK_DROP_DOWN(state->signal_type_combo));

    //DEBUG PRINT 4
    fprintf(stderr, "[GUI_GEN] signal_type=%u (0=sine,1=lin,2=log)\n", signal_type);

    state->signal_params.type = (SignalType) signal_type;
    state->signal_params.is_active = 1;

    switch (signal_type) {
        case SIGNAL_SINE: {
            GtkSpinButton *freq_spin = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sine_freq_spin"));
            GtkScale *amp_scale = GTK_SCALE(gtk_builder_get_object(builder, "sine_amp_scale"));

            state->signal_params.frequency = gtk_spin_button_get_value(freq_spin);
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(amp_scale));
            break;
        }
        case SIGNAL_LINEAR_SWEEP: {
            GtkSpinButton *start_spin = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_start_spin"));
            GtkSpinButton *end_spin = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_end_spin"));
            GtkSpinButton *duration_spin = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_duration_spin"));
            GtkScale *amp_scale = GTK_SCALE(gtk_builder_get_object(builder, "sweep_amp_scale"));

            state->signal_params.frequency = gtk_spin_button_get_value(start_spin);
            state->signal_params.frequency_end = gtk_spin_button_get_value(end_spin);
            state->signal_params.sweep_duration = gtk_spin_button_get_value(duration_spin);
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(amp_scale));
            break;
        }
        case SIGNAL_LOG_SWEEP: {
            GtkSpinButton *start_spin    = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_start_spin"));
            GtkSpinButton *end_spin      = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_end_spin"));
            GtkSpinButton *duration_spin = GTK_SPIN_BUTTON(gtk_builder_get_object(builder, "sweep_duration_spin"));
            GtkScale *amp_scale     = GTK_SCALE(gtk_builder_get_object(builder, "sweep_amp_scale"));

            state->signal_params.frequency = gtk_spin_button_get_value(start_spin);
            state->signal_params.frequency_end = gtk_spin_button_get_value(end_spin);
            state->signal_params.sweep_duration = gtk_spin_button_get_value(duration_spin);
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(amp_scale));

            //DEBUG PRINT 5
            fprintf(stderr, "[GUI_GEN] sweep f1=%.2f f2=%.2f dur=%.2f amp=%.2f\n",
                    state->signal_params.frequency,
                    state->signal_params.frequency_end,
                    state->signal_params.sweep_duration,
                    state->signal_params.amplitude);
            break;
        }
        case SIGNAL_WHITE_NOISE: {
            GtkScale *white_amp_scale = GTK_SCALE(gtk_builder_get_object(builder, "noise_amp_scale"));
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(white_amp_scale));
            break;
        }
        case SIGNAL_PINK_NOISE: {
            GtkScale *pink_amp_scale = GTK_SCALE(gtk_builder_get_object(builder, "noise_amp_scale"));
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(pink_amp_scale));
            break;
        }
        case SIGNAL_BROWNIAN_NOISE: {
            GtkScale *red_amp_scale = GTK_SCALE(gtk_builder_get_object(builder, "noise_amp_scale"));
            state->signal_params.amplitude = gtk_range_get_value(GTK_RANGE(red_amp_scale));
            break;
        }
        default:
            state->signal_params.is_active = 0;
            break;
    }

    audio_update_signal_params(&state->signal_params);

    refresh_status(state);

    //Hide dialog
    GtkWidget *dialog = GTK_WIDGET(gtk_builder_get_object(state->builder, "signal_params_dialog"));
    gtk_widget_set_visible(dialog, FALSE);
}

static void on_dialog_cancel(GtkButton *button, gpointer user_data)
{
    const GUIState *state = user_data;
    GtkWidget *dialog = GTK_WIDGET(gtk_builder_get_object(state->builder, "signal_params_dialog"));

    gtk_widget_set_visible(dialog, FALSE); //hide
}

//signal handler
static void on_device_changed(GObject *object, GParamSpec *pspec, gpointer user_data) {
    GUIState *state = user_data;
    const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));

    if (selected == GTK_INVALID_LIST_POSITION) {
        return;
    }

    const AudioDeviceInfo *info = audio_get_device_info(selected);
    if (info == NULL) return;

    int rc = audio_select_device(info->index);

    //Always sync GUI with reality! whether succeeded or not. Be honest to GUI
    state->is_streaming = audio_is_running();
    gtk_button_set_label(GTK_BUTTON(state->start_stop_button), state->is_streaming ? "Stop" : "Start");

    if (rc == 0) {
        state->channel_mode = CHANNEL_MODE_MONO;
        apply_channel_mode(state);
        refresh_status(state);
    } else {
        gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: Failed to switch device - reverted to previous");
    }
}

static void on_rescan_clicked(const GtkButton *button, gpointer user_data)
{
    (void)button;
    GUIState *state = user_data;

    const int old_count = audio_get_device_count();
    const int rc = audio_rescan_devices();

    if (rc != 0) {
        gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: Device rescan failed - see terminal");
        return;
    }

    const int new_count = audio_get_device_count();

    populate_device_combo(state);

    state->is_streaming = audio_is_running();
    gtk_button_set_label(GTK_BUTTON(state->start_stop_button), state->is_streaming ? "Stop" : "Start");

    char status[256];
    snprintf(status, sizeof(status), "Rescan: %d -> %d device(s)  |  Current: %s  |  %s", old_count, new_count, audio_get_device_name(), state->is_streaming ? "Running" : "Stopped");
    gtk_label_set_text(GTK_LABEL(state->status_label), status);
}

static void on_edit_signal_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    const GUIState *state = (GUIState*) user_data;
    show_signal_dialog(state);
}

static void on_signal_type_changed(GObject *object, GParamSpec *pspec, gpointer user_data)
{
    const GUIState *state = (GUIState*) user_data;
    show_signal_dialog(state);
}

//device combo box
static void populate_device_combo(GUIState *state)
{
    //GtkStringList *string_list = gtk_string_list_new(NULL);
    const int num_devices = audio_get_device_count();
    const char *current_name = audio_get_device_name();
    int selected_idx = 0;

    //Find current device in new list
    for (int i = 0; i < num_devices; i++) {
        const AudioDeviceInfo *info = audio_get_device_info(i);
        if (info && current_name && strcmp(info->name, current_name) == 0) {
            selected_idx = i;
            break;
        }
    }

    if (state->device_model == NULL) {
        state->device_model = gtk_string_list_new(NULL);

        //build list, pulse is alrerdy filtered in audio.c now
        for (int i = 0; i < num_devices; i++) {
            const AudioDeviceInfo *info = audio_get_device_info(i);
            if (info) {
                gtk_string_list_append(state->device_model, info->name);
            }
        }

        //create new dropdown
        GtkWidget *drop_down = gtk_drop_down_new(G_LIST_MODEL(state->device_model), NULL);

        //Replace the old combo box with the new drop-down
        //Get parent container and replace child
        GtkWidget *parent = gtk_widget_get_parent(state->device_combo);
        if (parent) {
            gtk_box_remove(GTK_BOX(parent), state->device_combo);
            gtk_box_append(GTK_BOX(parent), drop_down);
            gtk_widget_set_hexpand(drop_down, TRUE);
            state->device_combo = drop_down;
        }
        //set selection before connecting the signal
        gtk_drop_down_set_selected(GTK_DROP_DOWN(state->device_combo), selected_idx);

        //now connect the signal
        g_signal_connect(state->device_combo, "notify::selected", G_CALLBACK(on_device_changed), state);

        return;
    }

    //mutate model in place, never destroy widget
    g_signal_handlers_block_by_func(state->device_combo, G_CALLBACK(on_device_changed), state);
    gtk_string_list_splice(state->device_model, 0, g_list_model_get_n_items(G_LIST_MODEL(state->device_model)), NULL);

    for (int i = 0; i < num_devices; i++) {
        const AudioDeviceInfo *info = audio_get_device_info(i);
        if (info) {
            gtk_string_list_append(state->device_model, info->name);
        }
    }

    gtk_drop_down_set_selected(GTK_DROP_DOWN(state->device_combo), selected_idx);
    g_signal_handlers_unblock_by_func(state->device_combo, G_CALLBACK(on_device_changed), state);
}


static void populate_signal_type_combo(GUIState *state)
{
    GtkStringList *string_list = gtk_string_list_new(NULL);
    const char *signal_names[] = {
        "Sine Wave",
        "Linear Sweep",
        "Logarithmic Sweep",
        "White Noise",
        "Pink Noise",
        "Brownian Noise"
    };

    for (size_t i = 0; i < G_N_ELEMENTS(signal_names); i++) {
        gtk_string_list_append(string_list, signal_names[i]);
    }

    GtkWidget *drop_down = gtk_drop_down_new(G_LIST_MODEL(string_list), NULL);
    GtkWidget *parent = gtk_widget_get_parent(state->signal_type_combo);

    if (parent) {
        gtk_box_remove(GTK_BOX(parent), state->signal_type_combo);
        gtk_box_append(GTK_BOX(parent), drop_down);
        gtk_widget_set_hexpand(drop_down, TRUE);
        state->signal_type_combo = drop_down;

        //connect signal to open dialog when selection changes
        g_signal_connect(state->signal_type_combo, "notify::selected", G_CALLBACK(on_signal_type_changed), state);
    }
    gtk_drop_down_set_selected(GTK_DROP_DOWN(state->signal_type_combo), 0);
    g_object_unref(string_list);

    //TODO: better connect signal dialog when selection changes
}


/*------------------------------------------------------------
 * Drawing Helpers to be used across channels
 * ----------------------------------------------------------
 */

static void draw_waveform_common(cairo_t *cr, int width, int height, const float *buffer, int frames, double r, double g, double b, float sample_rate) {
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.10);
    cairo_paint(cr);

    PlotFrame frame;
    plot_frame_init(&frame, width, height, 50, 10, 10, 32);

    //time axis always covers the full FFT window, no jitter*/
    const float duration_ms = (sample_rate > 0.0f) ? (float)FFT_SIZE / sample_rate * 1000.0f : 23.0f;

    const AxisConfig x_axis = { .label = "Time", .unit = "ms", .min_value = 0.0, .max_value = (double)duration_ms, .log_scale = 0, .num_ticks = 5 };
    const AxisConfig y_axis = { .label = "Amplitude", .unit = "", .min_value = -1.0, .max_value = 1.0, .log_scale = 0, .num_ticks = 5 };

    plot_draw_axes(cr, &frame, &x_axis, &y_axis);

    if (frames < 2) return;

    cairo_save(cr);
    cairo_rectangle(cr, frame.plot_x, frame.plot_y, frame.plot_w, frame.plot_h);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, r, g, b);
    cairo_set_line_width(cr, 1.5);

    for (int i = 0; i < frames; i++) {
        const double t_ms = (sample_rate > 0.0f) ? (double)i / sample_rate * 1000.0 : 0.0;
        const double px = plot_map_x(&frame, &x_axis, t_ms);
        const double py = plot_map_y(&frame, &y_axis, (double)buffer[i]);
        if (i == 0) {
            cairo_move_to(cr, px, py);
        }else {
            cairo_line_to(cr, px, py);
        }
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void draw_spectrum_common(cairo_t *cr, const int width, const int height, const float *spectrum, int num_bins, double r, double g, double b, float sample_rate) {
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.10);
    cairo_paint(cr);

    PlotFrame frame;
    plot_frame_init(&frame, width, height, 65, 10, 15, 40);

    const double nyquist = (double)sample_rate * 0.5;

    //Fixed y-axis on log scale (1e-6 to 1.0) -> no jitter, covers 6 decades of audio range
    const AxisConfig x_axis = { .label = "Frequency", .unit = "Hz", .min_value = 20.0, .max_value = nyquist, .log_scale = 1, .num_ticks = 0 };
    const AxisConfig y_axis = { .label = "Magnitude", .unit = "", .min_value = 1e-6, .max_value = 1.0, .log_scale = 1, .num_ticks = 0 };

    plot_draw_axes(cr, &frame, &x_axis, &y_axis);

    cairo_save(cr);
    cairo_rectangle(cr, frame.plot_x, frame.plot_y, frame.plot_w, frame.plot_h);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, r, g, b);
    cairo_set_line_width(cr, 1.5);

    //Find first bin whose frequency is >= x_axis.min_value (skip DC bin 0)
    int first_bin = -1;
    for (int i = 1; i < num_bins; i++) {
        const double hz = (double)i * sample_rate / ((double)num_bins * 2.0);
        if (hz >= x_axis.min_value) {
            first_bin = i;
            break;
        }
    }
    if (first_bin < 0) {
        cairo_restore(cr);
        return;
    }

    //Seed the trace at the left plot edge (same y as first bin), so it touches the y-axis
    const double first_y = plot_map_y(&frame, &y_axis, (double)spectrum[first_bin]);
    cairo_move_to(cr, frame.plot_x, first_y);

    //Draw the actual trace from first_bin to the last bin
    for (int i = first_bin; i < num_bins; i++) {
        const double hz = (double)i * sample_rate / ((double)num_bins * 2.0);
        const double px = plot_map_x(&frame, &x_axis, hz);
        double py = plot_map_y(&frame, &y_axis, (double)spectrum[i]);

        //Clamp y to plot region (guards against FFT peaks that exceed 1.0)
        if (py < frame.plot_y) py = frame.plot_y;
        if (py > frame.plot_y + frame.plot_h) py = frame.plot_y + frame.plot_h;

        cairo_line_to(cr, px, py);
    }

    //Extend to right plot edge (same y as last bin), so it touches the right side
    const double last_y = plot_map_y(&frame, &y_axis, (double)spectrum[num_bins - 1]);
    cairo_line_to(cr, frame.plot_x + frame.plot_w, last_y);

    cairo_stroke(cr);
    cairo_restore(cr);
}

/*--------------------------------------------------------
 * channel-specific drawing callbacks
 * -------------------------------------------------------------
 */

static void on_draw_waveform_ch1(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*)user_data;

    draw_waveform_common(cr, width, height, state->waveform_buffer_ch1, state->waveform_frames, 0.2, 1.0, 0.3, (float)SAMPLE_RATE);
}

static void on_draw_waveform_ch2(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*)user_data;
    draw_waveform_common(cr, width, height, state->waveform_buffer_ch2, state->waveform_frames, 1.0, 0.6, 0.1, (float)SAMPLE_RATE);
}

static void on_draw_spectrum_ch1(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*) user_data;
    draw_spectrum_common(cr, width, height, state->spectrum_buffer_ch1, state->num_freq_bins, 0.0, 0.8, 1.0, (float)SAMPLE_RATE);
}

static void on_draw_spectrum_ch2(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*) user_data;
    draw_spectrum_common(cr, width, height, state->spectrum_buffer_ch2, state->num_freq_bins, 0.9, 0.3, 0.9, (float)SAMPLE_RATE);
}

static void draw_h12_common(cairo_t *cr, const int width, const int height, const float *h12_mag_db, const int num_bins, const int complete) {
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.10);
    cairo_paint(cr);

    PlotFrame frame;
    plot_frame_init(&frame, width, height, 65, 12, 20, 42);

    const AxisConfig x_axis = { .label = "Frequency", .unit = "Hz", .min_value = 20.0, .max_value = 22050.0, .log_scale = 1, .num_ticks = 0 };
    const AxisConfig y_axis = { .label = "Magnitude", .unit = "dB", .min_value = -60.0, .max_value = 20.0, .log_scale = 0, .num_ticks = 5 };

    plot_draw_axes(cr, &frame, &x_axis, &y_axis);

    if (!complete || !h12_mag_db) {
        cairo_set_source_rgb(cr, 0.55, 0.55, 0.60);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 14);
        cairo_move_to(cr, frame.plot_x + 20, frame.plot_y + frame.plot_h / 2.0 - 10);
        cairo_show_text(cr, "Click 'Measure' to acquire H\u2081\u2082");
        return;
    }

    //Trace
    cairo_save(cr);
    cairo_rectangle(cr, frame.plot_x, frame.plot_y, frame.plot_w, frame.plot_h);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, 0.2, 0.9, 0.7);
    cairo_set_line_width(cr, 1.6);

    int started = 0;
    for (int i = 1; i < num_bins; i++) {
        const double hz = (double)i * (double)SAMPLE_RATE / ((double)(num_bins - 1) * 2.0);
        if (hz < x_axis.min_value) continue;
        double db = (double)h12_mag_db[i];
        if (db < -60.0) db = -60.0;
        if (db >  20.0) db =  20.0;

        const double px = plot_map_x(&frame, &x_axis, hz);
        const double py = plot_map_y(&frame, &y_axis, db);
        if (!started) {
            cairo_move_to(cr, px, py);
            started = 1;
        }else {
            cairo_line_to(cr, px, py);
        }
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void draw_coherence_common(cairo_t *cr, const int width, const int height, const float *coh, const int num_bins, const int complete) {
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.10);
    cairo_paint(cr);

    PlotFrame frame;
    plot_frame_init(&frame, width, height, 68, 12, 20, 42);

    const AxisConfig x_axis = { .label = "Frequency", .unit = "Hz", .min_value = 20.0, .max_value = 22050.0, .log_scale = 1, .num_ticks = 0 };
    const AxisConfig y_axis = { .label = "Coherence", .unit = "\u03b3\u00b2", .min_value = 0.0, .max_value = 1.0, .log_scale = 0, .num_ticks = 5 };

    plot_draw_axes(cr, &frame, &x_axis, &y_axis);

    //Threshold line at γ² = 0.95
    {
        const double py = plot_map_y(&frame, &y_axis, 0.95);
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0.4, 0.7, 0.4, 0.5);
        cairo_set_line_width(cr, 1.0);
        cairo_set_dash(cr, (double[]){4.0, 4.0}, 2, 0.0);
        cairo_move_to(cr, frame.plot_x, py);
        cairo_line_to(cr, frame.plot_x + frame.plot_w, py);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    if (!complete || !coh) {
        cairo_set_source_rgb(cr, 0.55, 0.55, 0.60);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 14);
        cairo_move_to(cr, frame.plot_x + 20, frame.plot_y + frame.plot_h / 2.0 - 10);
        cairo_show_text(cr, "No measurement yet");
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, frame.plot_x, frame.plot_y, frame.plot_w, frame.plot_h);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, 0.95, 0.6, 0.9);
    cairo_set_line_width(cr, 1.6);

    int started = 0;
    for (int i = 1; i < num_bins; i++) {
        const double hz = (double)i * (double)SAMPLE_RATE / ((double)(num_bins - 1) * 2.0);
        if (hz < x_axis.min_value) continue;
        double v = (double)coh[i];
        if (v < 0.0) v = 0.0;
        if (v > 1.0) v = 1.0;

        const double px = plot_map_x(&frame, &x_axis, hz);
        const double py = plot_map_y(&frame, &y_axis, v);
        if (!started) {
            cairo_move_to(cr, px, py);
            started = 1;
        }else {
            cairo_line_to(cr, px, py);
        }
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void on_draw_h12(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*) user_data;
    draw_h12_common(cr, width, height, analysis_get_h12_mag_db(), state->measure_num_bins, state->measurement_complete);
}

static void on_draw_coherence(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void) area;
    const GUIState *state = (GUIState*) user_data;
    draw_coherence_common(cr, width, height, analysis_get_coherence(), state->measure_num_bins, state->measurement_complete);
}

//15 beast arguments: TODOO: use less arguments (try split the function into two) ??
static void draw_curve_with_axes(cairo_t *cr, const int width, const int height, const float *data, const int *valid_mask, const int num_bins,
    const double y_min, const double y_max, const int y_log, const char *y_label, const char *y_unit, const double r, const double g, const double b, const double f_limit, const char *no_data_msg)
{
    cairo_set_source_rgb(cr, 0.08, 0.08, 0.10);
    cairo_paint(cr);

    PlotFrame frame;
    plot_frame_init(&frame, width, height, 65, 12, 20, 42);

    const double nyquist = (double)SAMPLE_RATE * 0.5;
    const AxisConfig x_axis = { .label = "Frequency", .unit = "Hz", .min_value = 20.0, .max_value = nyquist, .log_scale = 1, .num_ticks = 0 };
    const AxisConfig y_axis = { .label = y_label, .unit = y_unit, .min_value = y_min, .max_value = y_max, .log_scale = y_log, .num_ticks = 5 };

    plot_draw_axes(cr, &frame, &x_axis, &y_axis);

    //Draw plane-wave limit line
    if (f_limit > 0.0 && f_limit < nyquist) {
        const double px = plot_map_x(&frame, &x_axis, f_limit);
        cairo_save(cr);
        cairo_set_source_rgba(cr, 1.0, 0.3, 0.3, 0.6); //Red dashed line
        cairo_set_line_width(cr, 1.5);
        cairo_set_dash(cr, (double[]){6.0, 4.0}, 2, 0.0);
        cairo_move_to(cr, px, frame.plot_y);
        cairo_line_to(cr, px, frame.plot_y + frame.plot_h);
        cairo_stroke(cr);

        //Label it: Optional
        cairo_set_source_rgba(cr, 1.0, 0.3, 0.3, 0.8);
        cairo_set_font_size(cr, 10);
        cairo_move_to(cr, px + 4, frame.plot_y + 12);
        cairo_show_text(cr, "Plane-Wave Limit");
        cairo_restore(cr);
    }

    if (data == NULL || valid_mask == NULL || num_bins <= 1) {
        cairo_set_source_rgb(cr, 0.55, 0.55, 0.60);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 14);
        cairo_move_to(cr, frame.plot_x + 20, frame.plot_y + frame.plot_h / 2.0 - 10);
        cairo_show_text(cr, no_data_msg ? no_data_msg : "");
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, frame.plot_x, frame.plot_y, frame.plot_w, frame.plot_h);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, r, g, b);
    cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    int started = 0;
    int prev_valid = 0;
    for (int i =1; i < num_bins; i++) {
        if (!valid_mask[i]) {
            prev_valid = 0;
            continue;
        }

        const double hz = (double)i * (double)SAMPLE_RATE / ((double)(num_bins - 1) * 2.0);
        if (hz < x_axis.min_value) {
            continue;
        }

        double v = (double)data[i];
        if (!isfinite(v)) {
            prev_valid = 0;
            continue;
        }
        if (y_log && v <= 0.0) {
            prev_valid = 0;
            continue;
        }

        if (v < y_min) v = y_min;
        if (v > y_max) v = y_max;

        const double px = plot_map_x(&frame, &x_axis, hz);
        const double py = plot_map_y(&frame, &y_axis, v);

        if (!started || !prev_valid) {
            cairo_move_to(cr, px, py);
            started = 1;
        } else {
            cairo_line_to(cr, px, py);
        }
        prev_valid = 1;
    }
    cairo_stroke(cr);
    cairo_restore(cr);
    //uuuuf!!
}

static void on_draw_tl(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void)area;
    const GUIState *state = (GUIState*) user_data;
    const int ready = state->reference_loaded && state->measurement_complete;
    const char *msg = (!state->reference_loaded) ? "No reference loaded" : (!state->measurement_complete ? "Click 'Measure' to acquire" : "");
    const double f_limit = state->experiment ? state->experiment->plane_wave_limit_hz : 0.0;

    draw_curve_with_axes(cr, width, height, ready ? transmission_get_TL_db() : NULL, ready ? transmission_get_tl_valid() : NULL,
                         state->measure_num_bins, -10.0, 80.0, 0, "TL", "dB", 0.3, 0.9, 0.7, f_limit, msg);
}

static void on_draw_alpha(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void)area;
    const GUIState *state = (GUIState*) user_data;
    const int ready = state->reference_loaded && state->measurement_complete;
    const char *msg = (!state->reference_loaded) ? "No reference loaded" : (!state->measurement_complete ? "Click 'Measure' to acquire" : "");
    const double f_limit = state->experiment ? state->experiment->plane_wave_limit_hz : 0.0;

    draw_curve_with_axes(cr, width, height, ready ? transmission_get_inferred_alpha() : NULL, ready ? transmission_get_tl_valid() : NULL,
                         state->measure_num_bins, -0.2, 1.2, 0, "α", "", 0.9, 0.7, 0.3, f_limit, msg);
}

static void on_draw_phase(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void)area;
    const GUIState *state = (GUIState*) user_data;
    const int ready = state->reference_loaded && state->measurement_complete;
    const char *msg = (!state->reference_loaded) ? "No reference loaded" : (!state->measurement_complete ? "Click 'Measure' to acquire" : "");
    const double f_limit = state->experiment ? state->experiment->plane_wave_limit_hz : 0.0;

    draw_curve_with_axes(cr, width, height, ready ? transmission_get_phase_unwrapped() : NULL, ready ? transmission_get_tl_valid() : NULL,
                         state->measure_num_bins, -40.0, 10.0, 0, "Phase", "rad", 0.4, 0.6, 1.0, f_limit, msg);
}

static void on_draw_group_delay(GtkDrawingArea *area, cairo_t *cr, const int width, const int height, gpointer user_data) {
    (void)area;
    const GUIState *state = (GUIState*) user_data;
    const int ready = state->reference_loaded && state->measurement_complete;
    const char *msg = (!state->reference_loaded) ? "No reference loaded" : (!state->measurement_complete ? "Click 'Measure' to acquire" : "");
    const double f_limit = state->experiment ? state->experiment->plane_wave_limit_hz : 0.0;

    draw_curve_with_axes(cr, width, height, ready ? transmission_get_group_delay_us() : NULL, ready ? transmission_get_tl_valid() : NULL,
                         state->measure_num_bins, -200.0, 500.0, 0, "Group delay", "µs", 1.0, 0.5, 0.9, f_limit, msg);
}

static double tl_at_freq(const double hz_target, const int nb, const float *tl, const int *valid) {
    const double df = (double)SAMPLE_RATE / (2.0 * (double)(nb - 1));
    int b = (int)round(hz_target / df);

    if (b < 1) {
        b = 1;
    }
    if (b >= nb) {
        b = nb - 1;
    }
    return valid[b] ? (double)tl[b] : 0.0;
}

static void update_transmission_results(GUIState *state) {
    if (!state->reference_loaded) {
        gtk_label_set_text(GTK_LABEL(state->transmission_results_label), "No reference loaded.\n\n" "Place 'reference.txt' in the working directory, then Measure.");
        gtk_label_set_text(GTK_LABEL(state->diagnostics_results_label), "No reference loaded.");
        return;
    }

    if (!state->measurement_complete) {
        gtk_label_set_text(GTK_LABEL(state->transmission_results_label), "No measurement yet.\n\nClick 'Measure' to acquire a sample.");
        gtk_label_set_text(GTK_LABEL(state->diagnostics_results_label), "No measurement yet.");
        return;
    }

    const int nb = state->measure_num_bins;
    const float *tl_db = transmission_get_TL_db();
    const int *valid = transmission_get_tl_valid();

    const double tl_125 = tl_at_freq(  125.0, nb, tl_db, valid);
    const double tl_250 = tl_at_freq(  250.0, nb, tl_db, valid);
    const double tl_500 = tl_at_freq(  500.0, nb, tl_db, valid);
    const double tl_1k = tl_at_freq( 1000.0, nb, tl_db, valid);
    const double tl_2k = tl_at_freq( 2000.0, nb, tl_db, valid);
    const double tl_4k = tl_at_freq( 4000.0, nb, tl_db, valid);

    //compute valid band locally from tl_valid[]
    const double df_bin = (double)SAMPLE_RATE/ (2.0 * (double)(nb - 1));
    double valid_min_hz = 0.0, valid_max_hz = 0.0;
    int band_found = 0;

    for (int i = 1; i < nb; i++) {
        if (!valid[i]) {
            continue;
        }
        const double hz = (double)i * df_bin;
        if (!band_found) {
            valid_min_hz = hz;
            valid_max_hz = hz;
            band_found = 1;
        } else {
            if (hz < valid_min_hz) valid_min_hz = hz;
            if (hz > valid_max_hz) valid_max_hz = hz;
        }
    }

    char buf_t[1024];
    snprintf(buf_t, sizeof(buf_t),
             "TL @  125 Hz : %6.2f dB\n"
             "TL @  250 Hz : %6.2f dB\n"
             "TL @  500 Hz : %6.2f dB\n"
             "TL @   1 kHz : %6.2f dB\n"
             "TL @   2 kHz : %6.2f dB\n"
             "TL @   4 kHz : %6.2f dB\n"
             "_______________________\n"
             "Mean TL      : %6.2f dB\n"
             "Min / Max    : %6.2f / %6.2f dB\n"
             "Inferred α   : %6.3f\n"
             "Negative-α bins : %d\n"
             "Valid band   : %.0f – %.0f Hz\n"
             "Valid bins   : %d / %d\n"
             "Mean coherence : %.3f",
             tl_125, tl_250, tl_500, tl_1k, tl_2k, tl_4k,
             transmission_get_mean_tl_db(),
             transmission_get_min_tl_db(),
             transmission_get_max_tl_db(),
             transmission_get_mean_alpha(),
             transmission_get_num_negative_alpha_bins(),
             valid_min_hz,valid_max_hz,
             transmission_get_num_valid_tl_bins(), nb,
             transmission_get_diagnostics()->mean_coherence);

    gtk_label_set_text(GTK_LABEL(state->transmission_results_label), buf_t);

    char buf_d[512];
    snprintf(buf_d, sizeof(buf_d),
             "Mean τ_g        : %7.2f µs\n"
             "Phase span      : %7.3f rad\n"
             "Valid bins      : %d / %d\n"
             "Mean coherence  : %.3f",
             transmission_get_mean_group_delay_us(),
             transmission_get_phase_span_rad(),
             transmission_get_num_valid_tl_bins(), nb,
             transmission_get_diagnostics()->mean_coherence);

    gtk_label_set_text(GTK_LABEL(state->diagnostics_results_label), buf_d);
}


static void setup_update_derived_labels(GUIState *state) {
    const double T = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_temp_spin));
    const double Dia = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_diameter_spin)) / 1000.0;

    const double c0 = 331.3 + 0.606 * T;
    const double fmax = (Dia > 0.0) ? (0.586 * c0 / Dia) : 0.0;

    char buf[128];
    snprintf(buf, sizeof(buf), "Speed of sound: %.2f m/s", c0);
    gtk_label_set_text(GTK_LABEL(state->setup_speed_label), buf);

    snprintf(buf, sizeof(buf),"Plane wave limit: %.1f Hz", fmax);
    gtk_label_set_text(GTK_LABEL(state->setup_fmax_label), buf);
}

static void on_setup_temp_changed(GtkSpinButton *spin, gpointer user_data) {
    (void)spin;
    setup_update_derived_labels((GUIState*)user_data);
}

static void on_setup_geom_changed(GtkSpinButton *spin, gpointer user_data) {
    (void)spin;
    setup_update_derived_labels((GUIState*)user_data);
}

static void on_setup_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    if (state->measurement_active) {
        gtk_label_set_text(GTK_LABEL(state->status_label), "Cannot open during an active measurement.");
        return;
    }

    //populate widgets from current experiment config
    gtk_editable_set_text(GTK_EDITABLE(state->setup_name_entry), state->experiment->specimen_name);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(state->setup_thickness_spin), state->experiment->thickness_m * 1000.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(state->setup_diameter_spin), state->experiment->tube_diameter_m * 1000.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(state->setup_du_spin),state->experiment->du_m * 1000.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(state->setup_dd_spin), state->experiment->dd_m * 1000.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(state->setup_temp_spin), state->experiment->temperature_c);

    setup_update_derived_labels(state);

    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state->setup_progress), 0.0);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(state->setup_progress), "Idle");
    gtk_label_set_text(GTK_LABEL(state->setup_status_label), state->experiment->has_reference ? "Reference already loaded. Click Save to update, or Complete Setup to recapture." : "No reference captured yet.");

    gtk_widget_set_sensitive(state->setup_complete_button, TRUE);
    gtk_widget_set_sensitive(state->setup_save_button, state->experiment->has_reference);

    gtk_window_set_transient_for(GTK_WINDOW(state->setup_dialog), GTK_WINDOW(state->window));
    gtk_window_present(GTK_WINDOW(state->setup_dialog));
}

static void on_setup_complete_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    if (!state->is_streaming) {
        gtk_label_set_text(GTK_LABEL(state->setup_status_label), "ERROR: Stream not running. Click Start first.");
        return;
    }

    //Read metadata into experiment config
    strncpy(state->experiment->specimen_name, gtk_editable_get_text(GTK_EDITABLE(state->setup_name_entry)), sizeof(state->experiment->specimen_name) - 1);
    state->experiment->specimen_name[sizeof(state->experiment->specimen_name) - 1] = '\0';
    state->experiment->thickness_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_thickness_spin)) / 1000.0;
    state->experiment->tube_diameter_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_diameter_spin)) / 1000.0;
    state->experiment->du_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_du_spin)) / 1000.0;
    state->experiment->dd_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_dd_spin)) / 1000.0;
    state->experiment->temperature_c = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_temp_spin));

    experiment_update_derived(state->experiment);

    //Force a 10 second log sweep 100-2000 Hz
    state->signal_params.type = SIGNAL_LOG_SWEEP;
    state->signal_params.frequency = 100.0f;
    state->signal_params.frequency_end = 2000.0f;
    state->signal_params.sweep_duration = 10.0f;
    state->signal_params.amplitude = 0.5f;
    state->signal_params.is_active = 1;
    audio_update_signal_params(&state->signal_params);

    //Configure measurement
    const float duration_s = 10.0f;
    const uint64_t target_samples = (uint64_t)(duration_s * (float)SAMPLE_RATE);
    int target_segments =  1 + (int)((target_samples - MEASURE_FFT_SIZE) / MEASURE_SHIFT);

    if (target_segments < 4) {
        target_segments = 4;
    }
    if (target_segments > MEASURE_SEGMENTS_HARD_CAP) {
        target_segments = MEASURE_SEGMENTS_HARD_CAP;
    }
    measure_reset();
    measure_set_target_segments(target_segments);

    state->measurement_active = 1;
    state->measurement_complete = 0;
    state->target_segments = (uint64_t)target_segments;
    state->target_duration_s = duration_s;
    state->setup_capturing_ref = 1; //capturing now

    //snapshot
    state->measured_signal = state->signal_params;

    //disable export during reference capture
    gtk_widget_set_sensitive(state->export_button, FALSE);

    gtk_widget_set_sensitive(state->setup_complete_button, FALSE);
    gtk_widget_set_sensitive(state->setup_save_button, FALSE);
    gtk_label_set_text(GTK_LABEL(state->setup_status_label), "Capturing reference…");
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(state->setup_progress), "0%");
}

static void on_setup_save_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    //Read all fields incase user edited without recapturing
    strncpy(state->experiment->specimen_name, gtk_editable_get_text(GTK_EDITABLE(state->setup_name_entry)), sizeof(state->experiment->specimen_name) - 1);
    state->experiment->specimen_name[sizeof(state->experiment->specimen_name) - 1] = '\0';
    state->experiment->thickness_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_thickness_spin)) / 1000.0;
    state->experiment->tube_diameter_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_diameter_spin)) / 1000.0;
    state->experiment->du_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_du_spin)) / 1000.0;
    state->experiment->dd_m = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_dd_spin)) / 1000.0;
    state->experiment->temperature_c = gtk_spin_button_get_value(GTK_SPIN_BUTTON(state->setup_temp_spin));

    experiment_update_derived(state->experiment);

    if (experiment_save_json(state->experiment, "experiment_setup.json") == 0) {
        //Sync GUI state
        state->reference_loaded = state->experiment->has_reference;


        transmission_set_thickness_m(state->experiment->thickness_m);

        update_transmission_results(state);
        gtk_widget_queue_draw(state->tl_area);
        gtk_widget_queue_draw(state->alpha_area);
        gtk_widget_queue_draw(state->phase_area);
        gtk_widget_queue_draw(state->group_delay_area);

        gtk_label_set_text(GTK_LABEL(state->status_label), "Setup saved to 'experiment_setup.json'.");
    } else {
        gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: Failed to save experiment_setup.json.");
    }
    gtk_widget_set_visible(state->setup_dialog, FALSE);
}

static void on_setup_cancel_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    if (state->setup_capturing_ref) {
        state->measurement_active = 0;
        state->setup_capturing_ref = 0;
        measure_reset();
    }

    gtk_widget_set_visible(state->setup_dialog, FALSE);
}

static gboolean on_setup_dialog_closed(GtkWindow *dialog, gpointer user_data) {
    GUIState *state = user_data;

    if (state->setup_capturing_ref) {
        state->measurement_active = 0;
        state->setup_capturing_ref = 0;
        measure_reset();
    }

    gtk_widget_set_visible(GTK_WIDGET(dialog), FALSE);
    return GDK_EVENT_STOP;
}

static void on_export_csv_finished(GObject *source, GAsyncResult *result, gpointer user_data) {
    GUIState *state = user_data;
    GtkFileDialog *dialog = GTK_FILE_DIALOG(source);
    GError *error = NULL;

    GFile *file = gtk_file_dialog_save_finish(dialog, result, &error);
    if (!file) {
        if (error) {
            g_error_free(error);
        }
        return;
    }

    char *path = g_file_get_path(file);
    if (path) {
        const int rc = export_measurement_csv(path, state->experiment, &state->measured_signal, (double)state->target_duration_s, state->measure_num_bins, SAMPLE_RATE);
        if (rc == 0) {
            char msg[512];
            snprintf(msg, sizeof(msg), "Exported to '%s'", path);
            gtk_label_set_text(GTK_LABEL(state->status_label), msg);
        } else {
            gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: CSV export failed: see terminal.");
        }
        g_free(path);
    }
    g_object_unref(file);
}

static void on_export_csv_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    if (!state->reference_loaded || !state->measurement_complete) {
        gtk_label_set_text(GTK_LABEL(state->status_label), "Nothing to export: capture reference and measure first.");
        return;
    }

    //Default filename = <specimen_name>.csv
    char default_name[256];
    snprintf(default_name, sizeof(default_name), "%s.csv", state->experiment->specimen_name[0] ? state->experiment->specimen_name : "measurement");

    GtkFileDialog *dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Export Measurement CSV");
    gtk_file_dialog_set_initial_name(dialog, default_name);
    gtk_file_dialog_save(dialog, GTK_WINDOW(state->window), NULL, on_export_csv_finished, state);
    g_object_unref(dialog);
}


static gboolean update_plots(gpointer user_data)
{
    GUIState *state = user_data;

    if (!state->is_streaming) return G_SOURCE_CONTINUE;

    int in_ch = audio_get_input_channels();
    if (in_ch < 1) in_ch = 1;

    //Read a large block – drains the ring buffer
    const int samples_wanted = GUI_MAX_READ_FRAMES * in_ch;
    const int samples_read = ring_buffer_read(state->rb, state->interleaved_buffer, samples_wanted);
    if (samples_read <= 0) return G_SOURCE_CONTINUE;

    const int frames_read = samples_read / in_ch;

    //Deinterleave ALL frames
    for (int i = 0; i < frames_read; i++) {
        state->deinterleaved_ch1[i] = state->interleaved_buffer[i * in_ch + 0];
        state->deinterleaved_ch2[i] = (in_ch >= 2)
            ? state->interleaved_buffer[i * in_ch + 1]
            : 0.0f;
    }

    //Live display, keep only the most recent FFT_SIZE frames
    const int display_offset = (frames_read > FFT_SIZE) ? (frames_read - FFT_SIZE) : 0;
    const int display_count  = (frames_read > FFT_SIZE) ? FFT_SIZE : frames_read;
    for (int i = 0; i < display_count; i++) {
        state->waveform_buffer_ch1[i] = state->deinterleaved_ch1[display_offset + i];
        state->waveform_buffer_ch2[i] = state->deinterleaved_ch2[display_offset + i];
    }
    state->waveform_frames = display_count;

    //Channel mode detection (RMS-based, using deinterleaved buffers)
    if (state->channel_mode != CHANNEL_MODE_STEREO && in_ch >= 2 && frames_read > 0) {
        float rms1 = 0.0f, rms2 = 0.0f, rms_diff = 0.0f;
        for (int i = 0; i < frames_read; i++) {
            const float c1 = state->deinterleaved_ch1[i];
            const float c2 = state->deinterleaved_ch2[i];
            const float d  = c1 - c2;
            rms1 += c1*c1; rms2 += c2*c2; rms_diff += d*d;
        }
        const float inv = 1.0f / (float)frames_read;
        rms1 = sqrtf(rms1*inv);
        rms2 = sqrtf(rms2*inv);
        rms_diff = sqrtf(rms_diff*inv);

        int is_mono = 0;
        if (rms1 < 1e-3f && rms2 < 1e-3f) {
            is_mono = 1;
        }
        else if (rms2 < 1e-3f) {
            is_mono = 1;
        }
        else if (rms_diff < 0.1f * rms1) {
            is_mono = 1;
        }

        if (!is_mono) {
            state->channel_mode = CHANNEL_MODE_STEREO;
            apply_channel_mode(state);
            refresh_status(state);
        }
    }

    //Live spectra (from last FFT_SIZE)
    if (display_count >= FFT_SIZE) {
        compute_spectrum(state->waveform_buffer_ch1, state->spectrum_buffer_ch1, FFT_SIZE);
        compute_spectrum(state->waveform_buffer_ch2, state->spectrum_buffer_ch2, FFT_SIZE);
    }

    //Measurement, feed all captured frames
    if (state->measurement_active) {
        const int r = measure_feed_block(state->deinterleaved_ch1, state->deinterleaved_ch2, frames_read);
        if (r == 1) {
            state->measurement_active = 0;
            state->measurement_complete = 1;

            //reference capture completion path
            if (state->setup_capturing_ref) {
                const int nb = state->measure_num_bins;
                const float *g11 = measure_get_G11();
                const float *g22 = measure_get_G22();
                const float *g12r = measure_get_G12_real();
                const float *g12i = measure_get_G12_imag();

                //Populate experiment config H12 arrays
                for (int i = 0; i < nb; i++) {
                    if (g11[i] > 1e-20f) {
                        state->experiment->ref_real[i] = g12r[i] / g11[i];
                        state->experiment->ref_imag[i] = g12i[i] / g11[i];
                    } else {
                        state->experiment->ref_real[i] = 0.0f;
                        state->experiment->ref_imag[i] = 0.0f;
                    }
                }
                state->experiment->num_bins = nb;

                //transmission with the reference
                const int rc = transmission_capture_reference(g11, g22, g12r, g12i, state->experiment->thickness_m, SAMPLE_RATE);
                if (rc == 0) {
                    state->experiment->has_reference = transmission_has_reference();
                    state->experiment->valid_bins = transmission_get_diagnostics()->num_valid_bins;
                    state->experiment->mean_coherence = transmission_get_diagnostics()->mean_coherence;
                    state->reference_loaded = 1;

                    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state->setup_progress), 1.0);
                    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(state->setup_progress), "100%");
                    gtk_label_set_text(GTK_LABEL(state->setup_status_label), "Reference captured. Click Save to persist.");
                    gtk_widget_set_sensitive(state->setup_save_button, TRUE);
                    gtk_label_set_text(GTK_LABEL(state->status_label), "Reference captured. Save to persist.");
                } else {
                    gtk_label_set_text(GTK_LABEL(state->setup_status_label), "Capture FAILED. Check coherence and mic sealing.");
                    gtk_label_set_text(GTK_LABEL(state->status_label), "Reference capture failed.");
                }

                gtk_widget_set_sensitive(state->setup_complete_button, TRUE);
                state->setup_capturing_ref = 0;
                state->measurement_complete = 0; //dont trigger transmission_compute on stale data !!

            } else {
                //Normal sample measurement pathh
                analysis_compute(measure_get_G11(),
                                 measure_get_G22(),
                                 measure_get_G12_real(),
                                 measure_get_G12_imag());

                if (state->reference_loaded) {
                    transmission_compute(measure_get_G11(),
                                         measure_get_G22(),
                                         measure_get_G12_real(),
                                         measure_get_G12_imag(),
                                         SAMPLE_RATE);
                    update_transmission_results(state);

                    gtk_widget_queue_draw(state->tl_area);
                    gtk_widget_queue_draw(state->alpha_area);
                    gtk_widget_queue_draw(state->phase_area);
                    gtk_widget_queue_draw(state->group_delay_area);
                }

                gtk_widget_queue_draw(state->h12_area);
                gtk_widget_queue_draw(state->coherence_area);

                char status[512];
                snprintf(status, sizeof(status), "Measurement complete (%d segments, %.1f s)  |  Click 'Measure' to re-acquire",
                    measure_get_segments_done(), state->target_duration_s);
                gtk_label_set_text(GTK_LABEL(state->status_label), status);

                //enable export now that we have completed measurement
                if (state->reference_loaded) {
                    gtk_widget_set_sensitive(state->export_button, TRUE);
                }
            }

        } else if (r < 0) {
            state->measurement_active = 0;
            gtk_label_set_text(GTK_LABEL(state->status_label),
                               "ERROR: measurement feed failed");
        } else {
            //Time-based progress
            const uint64_t fed = measure_get_samples_fed();
            const float elapsed_s = (float)fed / (float)SAMPLE_RATE;
            float pct = 100.0f * elapsed_s / state->target_duration_s; // %

            if (pct > 100.0f) pct = 100.0f; //percentage clamp

            //Update setup dialog progress bar
            if (state->setup_capturing_ref) {
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state->setup_progress), pct / 100.0f);
                char ptext[64];
                snprintf(ptext, sizeof(ptext), "%.1f / %.1f s", elapsed_s, state->target_duration_s);
                gtk_progress_bar_set_text(GTK_PROGRESS_BAR(state->setup_progress), ptext);
            }

            char status[512];
            snprintf(status, sizeof(status),
                     "Measuring… %.1f / %.1f s (%.0f%%)  |  K=%d/%d",
                     elapsed_s, state->target_duration_s, pct,
                     measure_get_segments_done(),
                     measure_get_target_segments());
            gtk_label_set_text(GTK_LABEL(state->status_label), status);
        }
    }

    //Redraw live plots
    gtk_widget_queue_draw(state->waveform_area_ch1);
    gtk_widget_queue_draw(state->waveform_area_ch2);
    gtk_widget_queue_draw(state->spectrum_area_ch1);
    gtk_widget_queue_draw(state->spectrum_area_ch2);

    return G_SOURCE_CONTINUE;
}

static void on_measure_clicked(const GtkButton *button, gpointer user_data) {
    (void)button;
    GUIState *state = user_data;

    if (!state->is_streaming) {
        gtk_label_set_text(GTK_LABEL(state->status_label), "Start the stream before measuring.");
        return;
    }

    //determine target duration based on generated signal
    float duration_s;
    int is_sweep = 0;

    switch (state->signal_params.type) {
        case SIGNAL_LINEAR_SWEEP:
        case SIGNAL_LOG_SWEEP:
            duration_s = state->signal_params.sweep_duration;
            is_sweep = 1;
            break;
        case SIGNAL_SINE:
        case SIGNAL_WHITE_NOISE:
        case SIGNAL_PINK_NOISE:
        case SIGNAL_BROWNIAN_NOISE:
        default:
            duration_s = 5.0f; //default for stationary signals
            break;
    }
    if (duration_s < 1.0f) {
        duration_s = 1.0f;
    }

    //convert duration to target segment count
    const uint64_t target_samples = duration_s * (float)SAMPLE_RATE;
    int target_segments;

    if (target_samples <= MEASURE_FFT_SIZE) {
        target_segments = 1;
    } else {
        target_segments = 1 + (int)((target_samples - MEASURE_FFT_SIZE) / MEASURE_SHIFT);
    }

    if (target_segments < 4) target_segments = 4;
    if (target_segments > MEASURE_SEGMENTS_HARD_CAP) {
        target_segments = MEASURE_SEGMENTS_HARD_CAP;

        //Recompute the actual durstion we'll measure
        duration_s = (float)(MEASURE_FFT_SIZE + (uint64_t)(target_segments - 1) * MEASURE_SHIFT) / (float)SAMPLE_RATE;
    }

    //reset measurenmet, config target
    measure_reset();
    measure_set_target_segments(target_segments);

    state->measurement_active = 1;
    state->measurement_complete = 0;
    state->target_segments = (uint64_t)target_segments;
    state->target_duration_s = duration_s;

    //snapshot signal
    state->measured_signal = state->signal_params;

    //disable export while mesurement is running
    gtk_widget_set_sensitive(state->export_button, FALSE);

    //clear previous results on transfer tab
    gtk_widget_queue_draw(state->h12_area);
    gtk_widget_queue_draw(state->coherence_area);

    //for sweeps, trigger playback so that sweep and capture start together
    if (is_sweep) {
        state->signal_params.is_active = 1;
        audio_update_signal_params(&state->signal_params);
    }

    //switch to transfer tab so that we see progress
    GtkWidget *notebook = GTK_WIDGET(gtk_builder_get_object(state->builder, "main_notebook"));
    if (notebook) {
        gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), 1);
    }

    char status[512];
    snprintf(status, sizeof(status), "Measuring... 0.0 / %.1f  s (target: %d segments)", duration_s, target_segments);

    gtk_label_set_text(GTK_LABEL(state->status_label), status);
}

//start/stop button
static void on_start_stop_toggled(GtkToggleButton *button, gpointer user_data)
{
    GUIState *state = user_data;

    if (gtk_toggle_button_get_active(button)) {
        if (audio_start() == 0) {
            state->is_streaming = 1;
            gtk_button_set_label(GTK_BUTTON(button), "⏹ Stop");

            //Change to Red
            gtk_widget_remove_css_class(GTK_WIDGET(button), "suggested-action");
            gtk_widget_add_css_class(GTK_WIDGET(button), "destructive-action");

            refresh_status(state);
        } else {
            gtk_toggle_button_set_active(button, FALSE);
            gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: Failed to start stream");
        }
    } else {
        if (audio_stop() == 0) {
            state->is_streaming = 0;
            gtk_button_set_label(GTK_BUTTON(button), "▶ Start");

            //Change back to Green
            gtk_widget_remove_css_class(GTK_WIDGET(button), "destructive-action");
            gtk_widget_add_css_class(GTK_WIDGET(button), "suggested-action");

            //Clear all buffers
            state->waveform_frames = 0;
            memset(state->waveform_buffer_ch1, 0, state->fft_size * sizeof(float));
            memset(state->waveform_buffer_ch2, 0, state->fft_size * sizeof(float));
            memset(state->spectrum_buffer_ch1, 0, state->num_freq_bins * sizeof(float));
            memset(state->spectrum_buffer_ch2, 0, state->num_freq_bins * sizeof(float));

            gtk_widget_queue_draw(state->waveform_area_ch1);
            gtk_widget_queue_draw(state->waveform_area_ch2);
            gtk_widget_queue_draw(state->spectrum_area_ch1);
            gtk_widget_queue_draw(state->spectrum_area_ch2);

            refresh_status(state);

        } else {
            gtk_toggle_button_set_active(button, TRUE);
            gtk_label_set_text(GTK_LABEL(state->status_label), "ERROR: Failed to stop stream");
        }
    }
}

static void on_window_closed(GtkWindow *window, gpointer user_data)
{
    (void) window;
    const GUIState *state = user_data;

    if (state->is_streaming) {
        audio_stop();
    }
    //Use stored app pointer, window's application is already NULL here
    if (state->app != NULL) {
        g_application_release(G_APPLICATION(state->app));
        g_application_quit(G_APPLICATION(state->app));
    }
}


//setup draw funcs and signal handlers
static void setup_callbacks(GUIState *state) {
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->waveform_area_ch1), on_draw_waveform_ch1, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->waveform_area_ch2), on_draw_waveform_ch2, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->spectrum_area_ch1), on_draw_spectrum_ch1, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->spectrum_area_ch2), on_draw_spectrum_ch2, state, NULL);

    // for transfer tab
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->h12_area), on_draw_h12, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->coherence_area), on_draw_coherence, state, NULL);

    //Transmissdion and diagnostics tabs
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->tl_area), on_draw_tl, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->alpha_area), on_draw_alpha, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->phase_area), on_draw_phase, state, NULL);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(state->group_delay_area), on_draw_group_delay, state, NULL);

    //buttons
    g_signal_connect(state->start_stop_button, "toggled", G_CALLBACK(on_start_stop_toggled), state);
    g_signal_connect(state->measure_button, "clicked", G_CALLBACK(on_measure_clicked), state);
    g_signal_connect(state->rescan_button, "clicked", G_CALLBACK(on_rescan_clicked), state);

    //window
    g_signal_connect(state->window, "close-request", G_CALLBACK(on_window_closed), state);
}


//activation callback
static void app_activate(GtkApplication *app, const gpointer user_data)
{
    GUIState *state = user_data;

    g_application_hold(G_APPLICATION(app));

    //Register our custom icon path for the window icon
    GdkDisplay *display = gdk_display_get_default();
    GtkIconTheme *icon_theme = gtk_icon_theme_get_for_display(display);
    gtk_icon_theme_add_resource_path(icon_theme, "/com/saecstudio/ui"); //our GResource prefix
    gtk_window_set_default_icon_name("icon");

    //Add custom CSS for the splash screen and colours
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        ".splash-window { background-color: #0F172A; border-radius: 20px; }"
        ".destructive-action { background: #E53E3E; color: white; }"
    );
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_object_unref(css);

    //Force Dark Theme by default
    GtkSettings *settings = gtk_settings_get_default();
    g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);


    //GtkBuilder *builder = gtk_builder_new_from_file("main_window.ui");
    GtkBuilder *builder = gtk_builder_new_from_resource("/com/saecstudio/ui/main_window.ui");

    if (builder == NULL) {
        g_printerr("ERROR: Failed to load UI file.\n");
        return;
    }

    //Load setup_dialog.ui into same builder so widgets are retrievable
    {
        GError *error = NULL;
        if (!gtk_builder_add_from_resource(builder, "/com/saecstudio/ui/setup_dialog.ui", &error)) {
            g_printerr("ERROR: Failed to load setup_dialog.ui: %s\n", error ? error->message : "unknown error");
            if (error) {
                g_error_free(error);
            }
            return;
        }
    }

    //Main window widgets
    state->window = GTK_WIDGET(gtk_builder_get_object(builder, "main_window"));
    state->waveform_area_ch1 = GTK_WIDGET(gtk_builder_get_object(builder, "waveform_area_ch1"));
    state->waveform_area_ch2 = GTK_WIDGET(gtk_builder_get_object(builder, "waveform_area_ch2"));
    state->spectrum_area_ch1 = GTK_WIDGET(gtk_builder_get_object(builder, "spectrum_area_ch1"));
    state->spectrum_area_ch2 = GTK_WIDGET(gtk_builder_get_object(builder, "spectrum_area_ch2"));

    //Column containers, for hide/show
    state->waveform_col2    = GTK_WIDGET(gtk_builder_get_object(builder, "waveform_col2"));
    state->spectrum_col2    = GTK_WIDGET(gtk_builder_get_object(builder, "spectrum_col2"));

    //Transfer tab widgets
    state->h12_area         = GTK_WIDGET(gtk_builder_get_object(builder, "h12_area"));
    state->coherence_area   = GTK_WIDGET(gtk_builder_get_object(builder, "coherence_area"));

    //control bar widgets
    state->device_combo      = GTK_WIDGET(gtk_builder_get_object(builder, "device_combo"));
    state->signal_type_combo = GTK_WIDGET(gtk_builder_get_object(builder, "signal_type_combo"));
    state->start_stop_button = GTK_WIDGET(gtk_builder_get_object(builder, "start_stop_button"));
    state->measure_button    = GTK_WIDGET(gtk_builder_get_object(builder, "measure_button"));
    state->status_label      = GTK_WIDGET(gtk_builder_get_object(builder, "status_label"));

    //Dialog buttons
    state->generate_button   = GTK_WIDGET(gtk_builder_get_object(builder, "dialog_generate_button"));
    state->cancel_button     = GTK_WIDGET(gtk_builder_get_object(builder, "dialog_cancel_button"));
    GtkWidget *dialog        = GTK_WIDGET(gtk_builder_get_object(builder, "signal_params_dialog"));

    //Rescan button
    state->rescan_button     = GTK_WIDGET(gtk_builder_get_object(builder, "rescan_button"));

    //transmission and diagnostics widgets
    state->tl_area                    = GTK_WIDGET(gtk_builder_get_object(builder, "tl_area"));
    state->alpha_area                 = GTK_WIDGET(gtk_builder_get_object(builder, "alpha_area"));
    state->phase_area                 = GTK_WIDGET(gtk_builder_get_object(builder, "phase_area"));
    state->group_delay_area           = GTK_WIDGET(gtk_builder_get_object(builder, "group_delay_area"));
    state->transmission_results_label = GTK_WIDGET(gtk_builder_get_object(builder, "transmission_results_label"));
    state->diagnostics_results_label  = GTK_WIDGET(gtk_builder_get_object(builder, "diagnostics_results_label"));

    //Setip dialog widgets
    state->setup_button           = GTK_WIDGET(gtk_builder_get_object(builder, "setup_button"));
    state->setup_dialog           = GTK_WIDGET(gtk_builder_get_object(builder, "setup_dialog"));
    state->setup_name_entry       = GTK_WIDGET(gtk_builder_get_object(builder, "setup_name_entry"));
    state->setup_thickness_spin   = GTK_WIDGET(gtk_builder_get_object(builder, "setup_thickness_spin"));
    state->setup_diameter_spin    = GTK_WIDGET(gtk_builder_get_object(builder, "setup_diameter_spin"));
    state->setup_du_spin          = GTK_WIDGET(gtk_builder_get_object(builder, "setup_du_spin"));
    state->setup_dd_spin          = GTK_WIDGET(gtk_builder_get_object(builder, "setup_dd_spin"));
    state->setup_temp_spin        = GTK_WIDGET(gtk_builder_get_object(builder, "setup_temp_spin"));
    state->setup_speed_label      = GTK_WIDGET(gtk_builder_get_object(builder, "setup_speed_label"));
    state->setup_fmax_label       = GTK_WIDGET(gtk_builder_get_object(builder, "setup_fmax_label"));
    state->setup_progress         = GTK_WIDGET(gtk_builder_get_object(builder, "setup_progress"));
    state->setup_status_label     = GTK_WIDGET(gtk_builder_get_object(builder, "setup_status_label"));
    state->setup_complete_button  = GTK_WIDGET(gtk_builder_get_object(builder, "setup_complete_button"));
    state->setup_save_button      = GTK_WIDGET(gtk_builder_get_object(builder, "setup_save_button"));
    state->setup_cancel_button    = GTK_WIDGET(gtk_builder_get_object(builder, "setup_cancel_button"));
    state->export_button          = GTK_WIDGET(gtk_builder_get_object(builder, "export_button"));
    state->edit_signal_button     = GTK_WIDGET(gtk_builder_get_object(builder, "edit_signal_button"));

    if (!state->window || !state->waveform_area_ch1 || !state->waveform_area_ch2 || !state->spectrum_area_ch1
        || !state->spectrum_area_ch2 || !state->h12_area || !state->coherence_area || !state->waveform_col2 || !state->spectrum_col2
        || !state->device_combo || !state->signal_type_combo || !state->start_stop_button || !state->measure_button || !state->status_label
        || !state->generate_button || !state->cancel_button || !dialog || !state->rescan_button || !state->tl_area || !state->alpha_area
        || !state->phase_area || !state->group_delay_area || !state->transmission_results_label || !state->diagnostics_results_label
        || !state->setup_button || !state->setup_dialog || !state->setup_name_entry || !state->setup_thickness_spin || !state->setup_diameter_spin
        || !state->setup_du_spin || !state->setup_dd_spin || !state->setup_temp_spin || !state->setup_speed_label || !state->setup_fmax_label
        || !state->setup_progress || !state->setup_status_label || !state->setup_complete_button || !state->setup_save_button || !state->setup_cancel_button
        || !state->export_button || !state->edit_signal_button) {

        fprintf(stderr, "app_activate: Failed to get all widgets.\n");
        g_object_unref(builder);
        return;
    }

    state->builder = builder;

    //SPLASH SCREEN LOGIC!
    GtkWidget *splash = gtk_window_new();
    gtk_window_set_default_size(GTK_WINDOW(splash), 400, 400);
    gtk_window_set_decorated(GTK_WINDOW(splash), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(splash), FALSE);
    gtk_widget_add_css_class(splash, "splash-window");

    //Wrap picture in a box to center it
    GtkWidget *splash_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(splash_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(splash_box, GTK_ALIGN_CENTER);

    //Load the image, GtkPicture scales nicely
    GtkWidget *pic = gtk_picture_new_for_resource("/com/saecstudio/ui/icon.png");
    gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
    gtk_widget_set_size_request(pic, 300, 300); //Keep it centered and sized

    gtk_box_append(GTK_BOX(splash_box), pic);
    gtk_window_set_child(GTK_WINDOW(splash), splash_box);

    gtk_window_present(GTK_WINDOW(splash));

    //Force splash screen to render immediately before we block on audio_init
    while (g_main_context_iteration(NULL, FALSE));

    //MOVED FROM main.c, see splash while audio probes the ALSA and ASIO/WASAPI devices
    printf("Initializing audio subsystem... ");
    if (audio_init(state->rb) != 0) {
        fprintf(stderr, "FAILED\n");
        gtk_window_destroy(GTK_WINDOW(splash));
        g_application_quit(G_APPLICATION(app));
        return;
    }
    printf("Ok (device: %s)\n", audio_get_device_name());

    //Now wait the remainder of the splash time so it stays visible, ~1.5s total
    GMainLoop *splash_loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(1200, (GSourceFunc)g_main_loop_quit, splash_loop); //Slightly shorter since init took time
    g_main_loop_run(splash_loop);
    g_main_loop_unref(splash_loop);

    //Destroy splash and show main window
    gtk_window_destroy(GTK_WINDOW(splash));


    //Ensure dialog buttons are visible
    gtk_widget_set_visible(state->generate_button, TRUE);
    gtk_widget_set_visible(state->cancel_button, TRUE);

    //Connect dialog signals
    g_signal_connect(dialog, "close-request", G_CALLBACK(on_dialog_closed), state);
    g_signal_connect(state->generate_button, "clicked", G_CALLBACK(on_dialog_generate), state);
    g_signal_connect(state->cancel_button, "clicked", G_CALLBACK(on_dialog_cancel), state);

    //To edit current signal params
    g_signal_connect(state->edit_signal_button, "clicked", G_CALLBACK(on_edit_signal_clicked), state);

    gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(state->window));

    state->device_model = NULL;

    //Populate combos
    populate_device_combo(state);
    populate_signal_type_combo(state);

    //Setup drawing + button callbacks
    setup_callbacks(state);

    //Now connect setup dialog signals
    g_signal_connect(state->setup_button,            "clicked", G_CALLBACK(on_setup_clicked), state);
    g_signal_connect(state->setup_temp_spin,         "value-changed", G_CALLBACK(on_setup_temp_changed), state);
    g_signal_connect(state->setup_diameter_spin,     "value-changed", G_CALLBACK(on_setup_geom_changed), state);
    g_signal_connect(state->setup_complete_button,   "clicked", G_CALLBACK(on_setup_complete_clicked), state);
    g_signal_connect(state->setup_save_button,       "clicked", G_CALLBACK(on_setup_save_clicked), state);
    g_signal_connect(state->setup_cancel_button,     "clicked", G_CALLBACK(on_setup_cancel_clicked), state);
    g_signal_connect(state->setup_dialog,            "close-request", G_CALLBACK(on_setup_dialog_closed), state);
    g_signal_connect(state->export_button,           "clicked", G_CALLBACK(on_export_csv_clicked), state);

    //Load saved experiment config if present
    if (experiment_load_json(state->experiment, "experiment_setup.json") == 0) {
        printf("experiment: loaded from 'experiment_setup.json'\n");
        if (state->experiment->has_reference) {
            //Restore reference into transmission.c
            transmission_set_reference_from_h12(
                state->experiment->ref_real,
                state->experiment->ref_imag,
                state->experiment->thickness_m,
                SAMPLE_RATE,
                state->experiment->num_bins,
                state->experiment->valid_bins,
                state->experiment->mean_coherence);
        }
    }

    state->reference_loaded = transmission_has_reference();
    state->setup_capturing_ref = 0;

    //Sync transmission thickness from experiment config
    transmission_set_thickness_m(state->experiment->thickness_m);

    update_transmission_results(state);

    //Initialize signal parameters
    state->signal_params.type = SIGNAL_SINE;
    state->signal_params.frequency = 440.0f;
    state->signal_params.frequency_end = 1000.0f;
    state->signal_params.amplitude = 0.5f;
    state->signal_params.sweep_duration = 5.0f;
    state->signal_params.is_active = 0;
    state->signal_params.sample_rate = SAMPLE_RATE;

    //init measurement state
    state->measurement_active = 0;
    state->measurement_complete = 0;

    //Default to Mono mode; will auto-switch to Stereo if detected
    state->channel_mode = CHANNEL_MODE_MONO;
    apply_channel_mode(state);

    refresh_status(state);

    /* Explicitly ensure the window is resizable from all edges.
     * Some window managers ignore the XML property if other hints are set.
     */
    gtk_window_set_resizable(GTK_WINDOW(state->window), TRUE);

    gtk_widget_set_sensitive(state->export_button, FALSE);

    gtk_window_present(GTK_WINDOW(state->window));

    //Auto-start stream
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(state->start_stop_button), TRUE);

    //Start update timer. 25ms = 40Hz to ensure we drain >= 2x audio production rate
    g_timeout_add(25, update_plots, state);
}


int gui_run(const int argc, char **argv, RingBuffer *rb) {
    if (rb == NULL) {
        fprintf(stderr, "gui_run: ring buffer is NULL\n");
        return -1;
    }

    //Init DSP measurement infra
    if (measure_init() != 0) {
        fprintf(stderr, "gui_run: measure_init failed\n");
        return -1;
    }
    if (analysis_init(measure_get_num_bins()) != 0) {
        fprintf(stderr, "gui_run: analysis_init failed\n");
        measure_free();
        return -1;
    }

    if (transmission_init(measure_get_num_bins()) != 0) {
        fprintf(stderr, "gui_run: transmission_init failed\n");
        analysis_free();
        measure_free();
        return -1;
    }

    GUIState *state = calloc(1, sizeof(GUIState));
    if (state == NULL) {
        fprintf(stderr, "gui_run: failed to allocate GUI state\n");
        measure_free();
        analysis_free();
        transmission_free();
        return -1;
    }

    state->rb = rb;
    state->fft_size = FFT_SIZE;
    state->num_freq_bins = FFT_SIZE / 2;
    state->measure_num_bins = measure_get_num_bins();
    state->is_streaming = 0;

    //Allovate experiment config ->loaded from JSON in app_activate()
    state->experiment = (ExperimentConfig*)malloc(sizeof(ExperimentConfig));
    if (!state->experiment) {
        fprintf(stderr, "gui_run: experiment allocation failed\n");
        free(state);
        measure_free();
        analysis_free();
        transmission_free();
        return -1;
    }
    experiment_init(state->experiment, state->measure_num_bins);

    state->channel_mode = CHANNEL_MODE_MONO;

    //Allocate all buffers
    state->interleaved_buffer  = (float*)malloc(GUI_MAX_READ_FRAMES * NUM_CHANNELS * sizeof(float));
    state->deinterleaved_ch1   = (float*)malloc(GUI_MAX_READ_FRAMES * sizeof(float));
    state->deinterleaved_ch2   = (float*)malloc(GUI_MAX_READ_FRAMES * sizeof(float));
    state->waveform_buffer_ch1 = (float*)malloc(FFT_SIZE * sizeof(float));
    state->waveform_buffer_ch2 = (float*)malloc(FFT_SIZE * sizeof(float));
    state->spectrum_buffer_ch1 = (float*)malloc((FFT_SIZE / 2) * sizeof(float));
    state->spectrum_buffer_ch2 = (float*)malloc((FFT_SIZE / 2) * sizeof(float));

    if (!state->interleaved_buffer  || !state->deinterleaved_ch1 ||
        !state->deinterleaved_ch2   || !state->waveform_buffer_ch1 ||
        !state->waveform_buffer_ch2 || !state->spectrum_buffer_ch1 ||
        !state->spectrum_buffer_ch2) {
        fprintf(stderr, "gui_run: buffer allocation failed\n");

        free(state->interleaved_buffer);
        free(state->deinterleaved_ch1);
        free(state->deinterleaved_ch2);
        free(state->waveform_buffer_ch1);
        free(state->waveform_buffer_ch2);
        free(state->spectrum_buffer_ch1);
        free(state->spectrum_buffer_ch2);
        free(state);
        measure_free();
        analysis_free();
        transmission_free();
        return -1;
        }

    //Clear all buffers and initialize scalar state
    memset(state->interleaved_buffer,  0, GUI_MAX_READ_FRAMES * NUM_CHANNELS * sizeof(float));
    memset(state->deinterleaved_ch1,   0, GUI_MAX_READ_FRAMES * sizeof(float));
    memset(state->deinterleaved_ch2,   0, GUI_MAX_READ_FRAMES * sizeof(float));
    memset(state->waveform_buffer_ch1, 0, FFT_SIZE * sizeof(float));
    memset(state->waveform_buffer_ch2, 0, FFT_SIZE * sizeof(float));
    memset(state->spectrum_buffer_ch1, 0, (FFT_SIZE / 2) * sizeof(float));
    memset(state->spectrum_buffer_ch2, 0, (FFT_SIZE / 2) * sizeof(float));

    state->waveform_frames = 0;
    state->measurement_active = 0;
    state->measurement_complete = 0;
    state->target_segments = 0;
    state->target_duration_s = 0.0f;

    GtkApplication *app = gtk_application_new("com.saecstudio.app", G_APPLICATION_DEFAULT_FLAGS);
    state->app = app;
    g_signal_connect(app, "activate", G_CALLBACK(app_activate), state);

    const int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);

    //Free all buffers
    free(state->interleaved_buffer);
    free(state->deinterleaved_ch1);
    free(state->deinterleaved_ch2);
    free(state->waveform_buffer_ch1);
    free(state->waveform_buffer_ch2);
    free(state->spectrum_buffer_ch1);
    free(state->spectrum_buffer_ch2);

    if (state->experiment) {
        experiment_free(state->experiment);
        free(state->experiment);
    }

    free(state);

    measure_free();
    analysis_free();
    transmission_free();

    return status;
}