// pd_sample_tracker — sample-based tracker for Playdate
// 8-track step sequencer, sample editor, mic recorder, 128 project slots

#include "pd_api.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <stdarg.h>

// ─────────────────────────────────────────────────────────────────────────────
// CONSTANTS
// ─────────────────────────────────────────────────────────────────────────────

#define SAMPLE_RATE         44100
#define NUM_TRACKS          8
#define MAX_STEPS           64
#define MAX_PATTERNS        16
#define MAX_SAMPLES         16
#define MAX_SAMPLE_FRAMES   (SAMPLE_RATE * 4)   // 4 seconds at 44100 Hz mono
#define NUM_VOICES          8
#define MAX_PROJECTS        128
#define DISPLAY_W           400
#define DISPLAY_H           240
#define HEADER_H            16
#define FOOTER_H            16
#define STEP_COL_W          18
#define TRACK_W             47
#define ROWS_VISIBLE        13

// MIDI note constants
#define NOTE_C4             60
#define NOTE_EMPTY          0xFF

// FX types for tracker steps
#define FX_NONE             0x00
#define FX_VOLUME           0x01   // Vxx – set volume
#define FX_PAN              0x02   // Pxx – set panning
#define FX_RETRIG           0x03   // Rxx – retrigger every xx ticks
#define FX_REVERSE          0x04   // RE  – play sample reversed

// App modes
#define MODE_TRACKER        0
#define MODE_SAMPLE_BROWSER 1
#define MODE_SAMPLE_EDITOR  2
#define MODE_RECORDER       3
#define MODE_PROJECT        4
#define MODE_PATTERN        5

// Tracker sub-modes
#define TRKMODE_PLAY        0
#define TRKMODE_EDIT        1

// Recorder states
#define REC_IDLE            0
#define REC_RECORDING       1
#define REC_STOPPED         2

// Project file magic strings
#define PRJ_MAGIC           "PSTR"
#define PRJ_FILE_MAGIC      "PRJT"

// ─────────────────────────────────────────────────────────────────────────────
// DATA TYPES
// ─────────────────────────────────────────────────────────────────────────────

typedef struct {
    int16_t* data;          // PCM frames (mono or interleaved stereo)
    int      frames;        // Total frame count
    int      sample_rate;   // Original sample rate
    int      channels;      // 1 = mono, 2 = stereo
    char     name[32];      // Display name
    char     filename[64];  // Relative path within save dir
    int      trim_start;    // First frame to play
    int      trim_end;      // One-past-last frame (0 = use frames)
    int      loop_start;    // Loop region start frame
    int      loop_end;      // Loop region end frame (0 = no loop)
    int      has_loop;      // 1 = looping enabled
    int      valid;         // 1 = slot occupied
} Sample;

typedef struct {
    uint8_t  sample;        // 0 = empty, 1–MAX_SAMPLES = sample slot (1-indexed)
    uint8_t  note;          // MIDI note (60 = C4), NOTE_EMPTY = unset
    uint8_t  volume;        // 0–255 (0xFF = default / full)
    uint8_t  pan;           // 0–255 (128 = centre)
    uint8_t  fx;            // FX command type
    uint8_t  fx_param;      // FX parameter byte
} TrackerStep;

typedef struct {
    TrackerStep steps[NUM_TRACKS][MAX_STEPS];
    uint8_t     length;     // Active step count (1–64)
    char        name[16];
} Pattern;

typedef struct {
    Pattern  patterns[MAX_PATTERNS];
    char     name[24];
    char     sample_files[MAX_SAMPLES][64]; // Sample filenames to restore on load
    uint16_t bpm;
    uint8_t  num_patterns;
    uint8_t  pad[1];
} Project;

typedef struct {
    int   active;
    int   sample_idx;       // 0-based index into samples[]
    float pos;              // Current frame position (fractional)
    float rate;             // Playback rate multiplier
    float vol_l, vol_r;     // Pre-computed per-channel volumes
    int   reverse;          // 1 = play backwards
    int   looping;
    int   track;            // Owning track (for choke)
} Voice;

// ─────────────────────────────────────────────────────────────────────────────
// PROJECT INDEX  (persisted as projects/index.bin)
// ─────────────────────────────────────────────────────────────────────────────

typedef struct {
    char    magic[4];               // "PSTR"
    uint8_t version;
    uint8_t pad[3];
    char    names[MAX_PROJECTS][24];
    uint8_t used[MAX_PROJECTS];
} ProjectIndex;

// ─────────────────────────────────────────────────────────────────────────────
// APPLICATION STATE
// ─────────────────────────────────────────────────────────────────────────────

typedef struct {
    PlaydateAPI* pd;

    // Fonts
    LCDFont* font_body;
    LCDFont* font_header;

    int mode;               // Current top-level screen

    // ── Samples ──────────────────────────────────────────────────
    Sample samples[MAX_SAMPLES];

    // ── Audio engine ─────────────────────────────────────────────
    Voice        voices[NUM_VOICES];
    SoundSource* audio_source;

    // ── Tracker ──────────────────────────────────────────────────
    int      trk_mode;
    int      trk_pattern;
    int      trk_cursor_step;
    int      trk_cursor_track;
    int      trk_scroll;
    int      trk_playing;
    int      trk_current_step;
    float    trk_step_clock;
    uint32_t trk_last_audio_time;
    float    trk_crank_accum;

    // ── Pattern arranger ─────────────────────────────────────────
    int arr_cursor;

    // ── Sample browser ───────────────────────────────────────────
    int  sbr_cursor;
    int  sbr_scroll;
    float sbr_crank_accum;

    // ── Sample editor ─────────────────────────────────────────────
    int   sed_sample;       // Index into samples[]
    int   sed_field;        // 0=trim_start 1=trim_end 2=loop_start 3=loop_end 4=loop_on
    int   sed_zoom;         // Frames per waveform pixel
    int   sed_scroll;       // Waveform scroll offset in frames
    float sed_crank_accum;

    // ── Recorder ──────────────────────────────────────────────────
    int      rec_state;
    int16_t* rec_buf;       // Allocated on first use (MAX_SAMPLE_FRAMES * 2 bytes)
    int      rec_frames;
    char     rec_name[32];
    float    rec_vu;        // Smoothed VU level

    // ── Project browser ───────────────────────────────────────────
    int   prj_cursor;
    int   prj_scroll;
    float prj_crank_accum;

    // ── Current project ───────────────────────────────────────────
    Project  project;
    int      project_idx;
    int      project_dirty;

    // ── Project index ─────────────────────────────────────────────
    ProjectIndex prj_index;

    int frame_counter;
} App;

static App*         g_app = NULL;
static PlaydateAPI* g_pd  = NULL;

// ─────────────────────────────────────────────────────────────────────────────
// UTILITY
// ─────────────────────────────────────────────────────────────────────────────

static const char* note_names_str[] = {
    "C-", "C#", "D-", "D#", "E-", "F-",
    "F#", "G-", "G#", "A-", "A#", "B-"
};

static void note_to_str(uint8_t note, char out[4]) {
    if (note == NOTE_EMPTY) { memcpy(out, "---", 4); return; }
    int oct = note / 12;
    int sem = note % 12;
    out[0] = note_names_str[sem][0];
    out[1] = note_names_str[sem][1];
    out[2] = (char)('0' + oct);
    out[3] = '\0';
}

static float note_to_rate(uint8_t note) {
    // Semitone ratio = 2^(1/12)
    int diff = (int)note - NOTE_C4;
    float r = 1.0f;
    if (diff > 0)      for (int i = 0; i < diff;  i++) r *= 1.05946309f;
    else if (diff < 0) for (int i = 0; i < -diff; i++) r /= 1.05946309f;
    return r;
}

static int alloc_voice(App* app, int track) {
    for (int i = 0; i < NUM_VOICES; i++)
        if (!app->voices[i].active) return i;
    // Steal: prefer same-track choke, then voice 0
    for (int i = 0; i < NUM_VOICES; i++)
        if (app->voices[i].track == track) return i;
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// WAV FILE I/O
// ─────────────────────────────────────────────────────────────────────────────

#pragma pack(push, 1)
typedef struct {
    char     riff[4];
    uint32_t file_size;
    char     wave[4];
    char     fmt_id[4];
    uint32_t fmt_size;
    uint16_t audio_fmt;
    uint16_t channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
    char     data_id[4];
    uint32_t data_size;
} WavHeader;
#pragma pack(pop)

static int wav_save(PlaydateAPI* pd, const char* path,
                    const int16_t* data, int frames, int channels)
{
    WavHeader h;
    memcpy(h.riff,    "RIFF", 4);
    memcpy(h.wave,    "WAVE", 4);
    memcpy(h.fmt_id,  "fmt ", 4);
    memcpy(h.data_id, "data", 4);
    h.fmt_size        = 16;
    h.audio_fmt       = 1;
    h.channels        = (uint16_t)channels;
    h.sample_rate     = SAMPLE_RATE;
    h.bits_per_sample = 16;
    h.block_align     = (uint16_t)(channels * 2);
    h.byte_rate       = SAMPLE_RATE * (uint32_t)(channels * 2);
    h.data_size       = (uint32_t)(frames * channels * 2);
    h.file_size       = 36 + h.data_size;

    SDFile* f = pd->file->open(path, kFileWrite | kFileReadData);
    if (!f) return -1;
    pd->file->write(f, &h, sizeof(h));
    pd->file->write(f, data, (unsigned int)(frames * channels * 2));
    pd->file->close(f);
    return 0;
}

// Returns 0 on success; populates s->data, s->frames, s->channels, s->sample_rate.
// Caller must memset s to zero before calling.
static int wav_load(PlaydateAPI* pd, const char* path, Sample* s) {
    SDFile* f = pd->file->open(path, kFileRead | kFileReadData);
    if (!f) return -1;

    WavHeader h;
    if (pd->file->read(f, &h, sizeof(h)) != (int)sizeof(h)) goto fail;
    if (memcmp(h.riff, "RIFF", 4) || memcmp(h.wave, "WAVE", 4)) goto fail;
    if (h.audio_fmt != 1 || h.bits_per_sample != 16) goto fail;

    int frames = (int)(h.data_size / (h.channels * 2));
    if (frames > MAX_SAMPLE_FRAMES) frames = MAX_SAMPLE_FRAMES;
    unsigned int bytes = (unsigned int)(frames * h.channels * 2);

    s->data = pd->system->realloc(NULL, bytes);
    if (!s->data) goto fail;

    int got = pd->file->read(f, s->data, bytes);
    pd->file->close(f);

    if (got < (int)(h.channels * 2)) {
        pd->system->realloc(s->data, 0);
        s->data = NULL;
        return -1;
    }
    s->frames      = got / (int)(h.channels * 2);
    s->sample_rate = (int)h.sample_rate;
    s->channels    = (int)h.channels;
    s->valid       = 1;
    return 0;

fail:
    pd->file->close(f);
    return -1;
}

// ─────────────────────────────────────────────────────────────────────────────
// SAMPLE MANAGER
// ─────────────────────────────────────────────────────────────────────────────

static void free_sample(App* app, int idx) {
    Sample* s = &app->samples[idx];
    if (s->data) { app->pd->system->realloc(s->data, 0); }
    memset(s, 0, sizeof(Sample));
}

static int sample_eff_start(const Sample* s) {
    return s->trim_start;
}
static int sample_eff_end(const Sample* s) {
    return (s->trim_end > 0) ? s->trim_end : s->frames;
}

// Load a WAV file from the samples/ data dir into slot idx.
// Tries "samples/<path>" first, then "<path>" directly.
static int sample_load(App* app, int idx, const char* filename) {
    if (app->samples[idx].valid) free_sample(app, idx);
    Sample* s = &app->samples[idx];

    char path[128];
    snprintf(path, sizeof(path), "samples/%s", filename);
    if (wav_load(app->pd, path, s) != 0) {
        if (wav_load(app->pd, filename, s) != 0) return -1;
    }
    // Derive display name from filename (strip path/extension)
    const char* base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    strncpy(s->name, base, 31); s->name[31] = '\0';
    char* dot = strrchr(s->name, '.'); if (dot) *dot = '\0';
    strncpy(s->filename, filename, 63); s->filename[63] = '\0';
    return 0;
}

// Scan samples/ directory and populate free slots with discovered WAV files.
typedef struct { App* app; int count; } ScanCtx;
static void sample_scan_cb(const char* fname, void* ud) {
    ScanCtx* ctx = (ScanCtx*)ud;
    const char* ext = strrchr(fname, '.');
    if (!ext || (ext[1] != 'w' && ext[1] != 'W')) return;
    // Find a free slot
    for (int i = 0; i < MAX_SAMPLES; i++) {
        if (!ctx->app->samples[i].valid) {
            sample_load(ctx->app, i, fname);
            ctx->count++;
            break;
        }
    }
}

static void sample_scan_dir(App* app) {
    ScanCtx ctx = { app, 0 };
    app->pd->file->listfiles("samples", sample_scan_cb, &ctx, 0);
}

// ─────────────────────────────────────────────────────────────────────────────
// AUDIO ENGINE
// ─────────────────────────────────────────────────────────────────────────────

static void voice_trigger(App* app, int track, int sample_1idx,
                           uint8_t note, uint8_t vol, uint8_t pan, int reverse)
{
    if (sample_1idx < 1 || sample_1idx > MAX_SAMPLES) return;
    int sidx = sample_1idx - 1;
    if (!app->samples[sidx].valid || !app->samples[sidx].data) return;

    int vi = alloc_voice(app, track);
    Voice* v = &app->voices[vi];
    Sample* s = &app->samples[sidx];

    float rate = note_to_rate(note == NOTE_EMPTY ? NOTE_C4 : note)
               * ((float)s->sample_rate / SAMPLE_RATE);
    float fvol = (vol == 0xFF) ? 1.0f : (float)vol / 255.0f;
    float fpan = (pan == 128) ? 0.0f : ((float)pan - 128.0f) / 128.0f;

    v->active    = 1;
    v->sample_idx = sidx;
    v->pos       = reverse ? (float)(sample_eff_end(s) - 1) : (float)sample_eff_start(s);
    v->rate      = rate;
    v->vol_l     = fvol * (fpan > 0.0f ? (1.0f - fpan) : 1.0f);
    v->vol_r     = fvol * (fpan < 0.0f ? (1.0f + fpan) : 1.0f);
    v->reverse   = reverse;
    v->looping   = 0;
    v->track     = track;
}

// Audio source callback – runs on the audio thread at 44100 Hz.
static int audio_callback(void* ctx, int16_t* left, int16_t* right, int len) {
    App* app = (App*)ctx;
    memset(left,  0, (unsigned int)(len * (int)sizeof(int16_t)));
    memset(right, 0, (unsigned int)(len * (int)sizeof(int16_t)));

    for (int vi = 0; vi < NUM_VOICES; vi++) {
        Voice* v = &app->voices[vi];
        if (!v->active) continue;

        Sample* s = &app->samples[v->sample_idx];
        if (!s->valid || !s->data) { v->active = 0; continue; }

        int s_start = sample_eff_start(s);
        int s_end   = sample_eff_end(s);
        int loop_s  = s->has_loop ? s->loop_start : s_start;
        int loop_e  = s->has_loop ? s->loop_end   : s_end;
        if (loop_e <= loop_s) loop_e = s_end;
        int ch = s->channels;

        for (int i = 0; i < len; i++) {
            int   pi   = (int)v->pos;
            float frac = v->pos - (float)pi;

            // Boundary check
            if (!v->reverse && pi >= s_end) {
                if (v->looping && s->has_loop) {
                    v->pos = (float)loop_s; pi = loop_s; frac = 0.0f;
                } else { v->active = 0; break; }
            } else if (v->reverse && pi < s_start) {
                if (v->looping && s->has_loop) {
                    v->pos = (float)(loop_e - 1); pi = loop_e - 1; frac = 0.0f;
                } else { v->active = 0; break; }
            }
            if (pi < s_start || pi >= s_end) { v->active = 0; break; }

            // Linear interpolation
            float sL, sR;
            if (ch == 1) {
                float a = (float)s->data[pi];
                int   ni = v->reverse ? pi - 1 : pi + 1;
                float b = (ni >= s_start && ni < s_end) ? (float)s->data[ni] : a;
                sL = sR = a + (b - a) * frac;
            } else {
                int pi2 = pi * 2;
                float aL = (float)s->data[pi2];
                float aR = (float)s->data[pi2 + 1];
                int   ni  = v->reverse ? pi - 1 : pi + 1;
                float bL = (ni >= s_start && ni < s_end) ? (float)s->data[ni*2]     : aL;
                float bR = (ni >= s_start && ni < s_end) ? (float)s->data[ni*2 + 1] : aR;
                sL = aL + (bL - aL) * frac;
                sR = aR + (bR - aR) * frac;
            }

            float oL = (float)left[i]  + sL * v->vol_l;
            float oR = (float)right[i] + sR * v->vol_r;
            left[i]  = (oL >  32767.0f) ? 32767 : (oL < -32768.0f) ? -32768 : (int16_t)oL;
            right[i] = (oR >  32767.0f) ? 32767 : (oR < -32768.0f) ? -32768 : (int16_t)oR;

            v->pos += v->reverse ? -v->rate : v->rate;

            // Forward loop wrap
            if (!v->reverse && v->looping && s->has_loop && v->pos >= (float)loop_e)
                v->pos -= (float)(loop_e - loop_s);
            // Reverse loop wrap
            if (v->reverse && v->looping && s->has_loop && v->pos < (float)loop_s)
                v->pos += (float)(loop_e - loop_s);
        }
    }
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
// MICROPHONE RECORDING
// ─────────────────────────────────────────────────────────────────────────────

// Called on the audio thread; writes incoming mono mic data to rec_buf.
static int mic_callback(void* ctx, int16_t* data, int len) {
    App* app = (App*)ctx;
    if (app->rec_state != REC_RECORDING || !app->rec_buf) return 0;

    // Update smoothed VU on audio thread (approx OK)
    float peak = 0.0f;
    for (int i = 0; i < len; i++) {
        float v = (float)data[i] / 32768.0f;
        if (v < 0.0f) v = -v;
        if (v > peak) peak = v;
    }
    app->rec_vu += (peak - app->rec_vu) * 0.3f;

    for (int i = 0; i < len && app->rec_frames < MAX_SAMPLE_FRAMES; i++)
        app->rec_buf[app->rec_frames++] = data[i];

    if (app->rec_frames >= MAX_SAMPLE_FRAMES)
        app->rec_state = REC_STOPPED;

    return 0;
}

static void rec_start(App* app) {
    if (!app->rec_buf)
        app->rec_buf = app->pd->system->realloc(NULL,
                           MAX_SAMPLE_FRAMES * sizeof(int16_t));
    if (!app->rec_buf) return;
    app->rec_frames = 0;
    app->rec_vu     = 0.0f;
    app->rec_state  = REC_RECORDING;
}

static void rec_stop(App* app) {
    if (app->rec_state == REC_RECORDING)
        app->rec_state = REC_STOPPED;
}

// Saves current recording to a new sample slot; returns the slot index or -1.
static int rec_save(App* app, const char* name) {
    if (!app->rec_buf || app->rec_frames == 0) return -1;
    // Find free sample slot (or overwrite last)
    int slot = -1;
    for (int i = 0; i < MAX_SAMPLES; i++)
        if (!app->samples[i].valid) { slot = i; break; }
    if (slot < 0) slot = MAX_SAMPLES - 1;

    app->pd->file->mkdir("samples");
    char path[128];
    snprintf(path, sizeof(path), "samples/%s.wav", name);
    if (wav_save(app->pd, path, app->rec_buf, app->rec_frames, 1) != 0)
        return -1;

    Sample* s = &app->samples[slot];
    if (s->valid) free_sample(app, slot);

    s->data = app->pd->system->realloc(NULL,
                  (unsigned int)(app->rec_frames * (int)sizeof(int16_t)));
    if (!s->data) return -1;
    memcpy(s->data, app->rec_buf, (unsigned int)(app->rec_frames * (int)sizeof(int16_t)));
    s->frames      = app->rec_frames;
    s->sample_rate = SAMPLE_RATE;
    s->channels    = 1;
    s->trim_start  = 0;
    s->trim_end    = 0;
    s->has_loop    = 0;
    s->valid       = 1;
    strncpy(s->name,     name, 31); s->name[31] = '\0';
    snprintf(s->filename, 64, "%s.wav", name);

    app->rec_state  = REC_IDLE;
    app->rec_frames = 0;
    return slot;
}

// ─────────────────────────────────────────────────────────────────────────────
// PROJECT MANAGEMENT  (128 slots)
// ─────────────────────────────────────────────────────────────────────────────

static void prj_index_load(App* app) {
    SDFile* f = app->pd->file->open("projects/index.bin", kFileRead | kFileReadData);
    if (f) {
        app->pd->file->read(f, &app->prj_index, sizeof(ProjectIndex));
        app->pd->file->close(f);
        if (memcmp(app->prj_index.magic, PRJ_MAGIC, 4) == 0) return;
    }
    // First run – build fresh index
    memset(&app->prj_index, 0, sizeof(ProjectIndex));
    memcpy(app->prj_index.magic, PRJ_MAGIC, 4);
    app->prj_index.version = 1;
    for (int i = 0; i < MAX_PROJECTS; i++)
        snprintf(app->prj_index.names[i], 24, "Project %d", i + 1);
}

static void prj_index_save(App* app) {
    app->pd->file->mkdir("projects");
    SDFile* f = app->pd->file->open("projects/index.bin",
                                    kFileWrite | kFileReadData);
    if (!f) return;
    app->pd->file->write(f, &app->prj_index, sizeof(ProjectIndex));
    app->pd->file->close(f);
}

static void prj_save(App* app, int idx) {
    if (idx < 0 || idx >= MAX_PROJECTS) return;
    app->pd->file->mkdir("projects");

    // Store current sample filenames so they can be reloaded
    for (int i = 0; i < MAX_SAMPLES; i++) {
        if (app->samples[i].valid)
            strncpy(app->project.sample_files[i], app->samples[i].filename, 63);
        else
            app->project.sample_files[i][0] = '\0';
    }

    char path[64];
    snprintf(path, sizeof(path), "projects/project_%03d.bin", idx);
    SDFile* f = app->pd->file->open(path, kFileWrite | kFileReadData);
    if (!f) return;
    char magic[4] = {PRJ_FILE_MAGIC[0], PRJ_FILE_MAGIC[1], PRJ_FILE_MAGIC[2], PRJ_FILE_MAGIC[3]};
    app->pd->file->write(f, magic, 4);
    app->pd->file->write(f, &app->project, sizeof(Project));
    app->pd->file->close(f);

    app->prj_index.used[idx] = 1;
    strncpy(app->prj_index.names[idx], app->project.name, 23);
    app->prj_index.names[idx][23] = '\0';
    prj_index_save(app);

    app->project_idx   = idx;
    app->project_dirty = 0;
}

static void prj_load(App* app, int idx) {
    if (idx < 0 || idx >= MAX_PROJECTS) return;

    // Stop playback before swapping project data
    app->trk_playing = 0;
    for (int i = 0; i < NUM_VOICES; i++) app->voices[i].active = 0;

    char path[64];
    snprintf(path, sizeof(path), "projects/project_%03d.bin", idx);
    SDFile* f = app->pd->file->open(path, kFileRead | kFileReadData);
    if (f) {
        char magic[4];
        app->pd->file->read(f, magic, 4);
        if (memcmp(magic, PRJ_FILE_MAGIC, 4) == 0)
            app->pd->file->read(f, &app->project, sizeof(Project));
        app->pd->file->close(f);
    } else {
        // Empty slot — initialise defaults
        memset(&app->project, 0, sizeof(Project));
        app->project.bpm          = 120;
        app->project.num_patterns = 1;
        app->project.patterns[0].length = 16;
        snprintf(app->project.name, 24, "%s", app->prj_index.names[idx]);
    }

    // Clamp / validate
    if (app->project.bpm < 20 || app->project.bpm > 400) app->project.bpm = 120;
    if (app->project.num_patterns < 1) app->project.num_patterns = 1;
    if (app->project.num_patterns > MAX_PATTERNS) app->project.num_patterns = MAX_PATTERNS;
    for (int p = 0; p < app->project.num_patterns; p++) {
        if (app->project.patterns[p].length < 1)  app->project.patterns[p].length = 16;
        if (app->project.patterns[p].length > MAX_STEPS) app->project.patterns[p].length = MAX_STEPS;
    }

    // Free existing samples and reload from project's file list
    for (int i = 0; i < MAX_SAMPLES; i++) {
        if (app->samples[i].valid) free_sample(app, i);
        if (app->project.sample_files[i][0] != '\0')
            sample_load(app, i, app->project.sample_files[i]);
    }

    app->project_idx   = idx;
    app->project_dirty = 0;
    app->trk_pattern   = 0;
    app->trk_mode      = TRKMODE_PLAY;
}

// ─────────────────────────────────────────────────────────────────────────────
// SEQUENCER ENGINE
// ─────────────────────────────────────────────────────────────────────────────

static void seq_fire_step(App* app, int step) {
    Pattern* pat = &app->project.patterns[app->trk_pattern];
    for (int t = 0; t < NUM_TRACKS; t++) {
        TrackerStep* ts = &pat->steps[t][step];
        if (ts->sample == 0) continue;

        int reverse = (ts->fx == FX_REVERSE);
        trigger_voice(app, t, ts->sample,
                      ts->note, ts->volume, ts->pan, reverse);
    }
}

static void seq_update(App* app) {
    if (!app->trk_playing) return;

    Pattern*  pat = &app->project.patterns[app->trk_pattern];
    uint32_t  now = app->pd->sound->getCurrentTime();
    float step_samp = (60.0f / (float)app->project.bpm / 4.0f) * (float)SAMPLE_RATE;

    if (app->trk_last_audio_time == 0) {
        app->trk_last_audio_time = now;
        app->trk_step_clock      = 0.0f;
    }

    uint32_t elapsed = (now >= app->trk_last_audio_time)
                       ? (now - app->trk_last_audio_time) : 0;
    app->trk_last_audio_time = now;
    app->trk_step_clock     += (float)elapsed;

    int fired = 0;
    while (app->trk_step_clock >= step_samp && fired < 4) {
        app->trk_step_clock -= step_samp;
        seq_fire_step(app, app->trk_current_step);
        app->trk_current_step = (app->trk_current_step + 1) % pat->length;
        fired++;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// DRAWING HELPERS
// ─────────────────────────────────────────────────────────────────────────────

static void ui_text(App* app, const char* s, int x, int y) {
    app->pd->graphics->drawText(s, strlen(s), kUTF8Encoding, x, y);
}

static void ui_textf(App* app, int x, int y, const char* fmt, ...) {
    char buf[128];
    va_list va;
    va_start(va, fmt);
    vsnprintf(buf, sizeof(buf), fmt, va);
    va_end(va);
    ui_text(app, buf, x, y);
}

static void ui_fill(App* app, int x, int y, int w, int h, LCDColor col) {
    app->pd->graphics->fillRect(x, y, w, h, col);
}
static void ui_rect(App* app, int x, int y, int w, int h, LCDColor col) {
    app->pd->graphics->drawRect(x, y, w, h, col);
}
static void ui_hline(App* app, int x, int y, int w) {
    app->pd->graphics->drawLine(x, y, x + w - 1, y, 1, kColorBlack);
}
static void ui_vline(App* app, int x, int y, int h) {
    app->pd->graphics->drawLine(x, y, x, y + h - 1, 1, kColorBlack);
}

static void ui_scrollbar(App* app, int x, int y, int h, int total, int vis, int scroll) {
    ui_rect(app, x, y, 4, h, kColorBlack);
    if (total <= vis) return;
    int bar_h = (h * vis) / total;
    if (bar_h < 4) bar_h = 4;
    int bar_y = y + (h - bar_h) * scroll / (total - vis);
    ui_fill(app, x, bar_y, 4, bar_h, kColorBlack);
}

static void ui_header(App* app, const char* label) {
    ui_fill(app, 0, 0, DISPLAY_W, HEADER_H, kColorBlack);
    app->pd->graphics->setDrawMode(kDrawModeInverted);
    ui_text(app, label, 4, 3);
    app->pd->graphics->setDrawMode(kDrawModeCopy);
}

static void ui_footer(App* app, const char* hints) {
    int fy = DISPLAY_H - FOOTER_H;
    ui_fill(app, 0, fy, DISPLAY_W, FOOTER_H, kColorBlack);
    app->pd->graphics->setDrawMode(kDrawModeInverted);
    ui_text(app, hints, 4, fy + 3);
    app->pd->graphics->setDrawMode(kDrawModeCopy);
}

// ─────────────────────────────────────────────────────────────────────────────
// TRACKER SCREEN
// ─────────────────────────────────────────────────────────────────────────────
//
// Layout (400×240):
//   Header row    y=0..15   – BPM, pattern, project name, play status
//   Track labels  y=16..29  – T1..T8 column headers
//   Step grid     y=30..209 – 13 rows × (14 + 1)px, 8 tracks × 47px + 18px step#
//   Footer row    y=224..239 – context hints

#define TRK_GRID_Y   30
#define TRK_ROW_H    14
#define TRK_COL(t)   (STEP_COL_W + (t) * TRACK_W)

static void draw_tracker(App* app) {
    PlaydateAPI* pd = app->pd;
    pd->graphics->clear(kColorWhite);
    Pattern* pat = &app->project.patterns[app->trk_pattern];

    // ── Header ──
    ui_fill(app, 0, 0, DISPLAY_W, HEADER_H, kColorBlack);
    pd->graphics->setDrawMode(kDrawModeInverted);
    ui_textf(app, 2,   2, "BPM:%d", app->project.bpm);
    ui_textf(app, 68,  2, "P:%d/%d", app->trk_pattern + 1, app->project.num_patterns);
    ui_text (app, app->trk_playing ? "\x10PLAY" : "\x12STOP", 136, 2);
    ui_textf(app, 200, 2, "%.20s", app->project.name);
    pd->graphics->setDrawMode(kDrawModeCopy);

    // ── Track label row ──
    ui_fill(app, STEP_COL_W, HEADER_H, DISPLAY_W - STEP_COL_W, TRK_ROW_H, kColorBlack);
    pd->graphics->setDrawMode(kDrawModeInverted);
    for (int t = 0; t < NUM_TRACKS; t++)
        ui_textf(app, TRK_COL(t) + 2, HEADER_H + 2, " T%d", t + 1);
    pd->graphics->setDrawMode(kDrawModeCopy);
    ui_hline(app, 0, HEADER_H + TRK_ROW_H - 1, DISPLAY_W);

    // ── Step grid ──
    for (int row = 0; row < ROWS_VISIBLE; row++) {
        int step = app->trk_scroll + row;
        if (step >= pat->length) break;

        int y = TRK_GRID_Y + row * (TRK_ROW_H + 1);

        // Step number cell
        int is_beat  = (step % 4 == 0);
        int is_now   = app->trk_playing && (step == app->trk_current_step);
        LCDColor snum_bg = (is_now) ? kColorBlack :
                           (is_beat ? kColorBlack : kColorWhite);
        ui_fill(app, 0, y, STEP_COL_W, TRK_ROW_H, snum_bg);
        if (is_now || is_beat) {
            pd->graphics->setDrawMode(kDrawModeInverted);
            ui_textf(app, 1, y + 2, "%02d", step + 1);
            pd->graphics->setDrawMode(kDrawModeCopy);
        } else {
            ui_textf(app, 1, y + 2, "%02d", step + 1);
        }

        // Track cells
        for (int t = 0; t < NUM_TRACKS; t++) {
            int x = TRK_COL(t);
            TrackerStep* ts = &pat->steps[t][step];

            int is_cursor = (app->trk_mode == TRKMODE_EDIT)
                         && (step == app->trk_cursor_step)
                         && (t    == app->trk_cursor_track);

            if (is_cursor) {
                ui_fill(app, x, y, TRACK_W - 1, TRK_ROW_H, kColorBlack);
                pd->graphics->setDrawMode(kDrawModeInverted);
            }

            if (ts->sample > 0) {
                char nbuf[4]; note_to_str(ts->note, nbuf);
                ui_textf(app, x + 1, y + 2, "%02X%s", ts->sample, nbuf);
            } else {
                ui_text(app, "  ---", x + 1, y + 2);
            }

            if (is_cursor) pd->graphics->setDrawMode(kDrawModeCopy);
            ui_vline(app, x - 1, y, TRK_ROW_H);
        }

        ui_hline(app, 0, y + TRK_ROW_H, DISPLAY_W);
    }

    // Vertical separator between step# and grid
    ui_vline(app, STEP_COL_W - 1, HEADER_H, DISPLAY_H - HEADER_H - FOOTER_H);

    // ── Footer ──
    if (app->trk_mode == TRKMODE_PLAY)
        ui_footer(app, "A:PLAY/STOP  B:EDIT  L/R:PATTERN  CRANK:BPM");
    else
        ui_footer(app, "DPAD:NAV  CRANK:SAMPLE  A:PREVIEW  B:PLAY");
}

// ─────────────────────────────────────────────────────────────────────────────
// SAMPLE BROWSER SCREEN
// ─────────────────────────────────────────────────────────────────────────────

#define SBR_ROW_H  18
#define SBR_VISIBLE ((DISPLAY_H - HEADER_H - FOOTER_H) / SBR_ROW_H)

static void draw_sample_browser(App* app) {
    app->pd->graphics->clear(kColorWhite);

    int loaded = 0;
    for (int i = 0; i < MAX_SAMPLES; i++) if (app->samples[i].valid) loaded++;

    char hdr[80];
    snprintf(hdr, sizeof(hdr), "SAMPLES  %d/%d  loaded", loaded, MAX_SAMPLES);
    ui_header(app, hdr);

    for (int i = 0; i < SBR_VISIBLE; i++) {
        int idx = app->sbr_scroll + i;
        if (idx >= MAX_SAMPLES) break;
        int y = HEADER_H + i * SBR_ROW_H;
        Sample* s = &app->samples[idx];

        int sel = (idx == app->sbr_cursor);
        if (sel) {
            ui_fill(app, 0, y, DISPLAY_W - 5, SBR_ROW_H, kColorBlack);
            app->pd->graphics->setDrawMode(kDrawModeInverted);
        }
        if (s->valid) {
            float dur = (float)s->frames / (float)s->sample_rate;
            ui_textf(app, 2, y + 4, "%02d %-20s %.1fs %dch", idx+1, s->name, dur, s->channels);
        } else {
            ui_textf(app, 2, y + 4, "%02d [empty]", idx + 1);
        }
        if (sel) app->pd->graphics->setDrawMode(kDrawModeCopy);
        ui_hline(app, 0, y + SBR_ROW_H - 1, DISPLAY_W);
    }

    ui_scrollbar(app, DISPLAY_W - 5, HEADER_H,
                 DISPLAY_H - HEADER_H - FOOTER_H,
                 MAX_SAMPLES, SBR_VISIBLE, app->sbr_scroll);

    ui_footer(app, "A:EDIT SAMPLE  B:BACK  CRANK/DPAD:SCROLL");
}

// ─────────────────────────────────────────────────────────────────────────────
// SAMPLE EDITOR SCREEN
// ─────────────────────────────────────────────────────────────────────────────

#define SED_WFM_Y  HEADER_H
#define SED_WFM_H  130
#define SED_PARAM_Y (SED_WFM_Y + SED_WFM_H + 2)

static void draw_waveform(App* app, Sample* s, int x, int y, int w, int h,
                           int scroll, int zoom)
{
    if (!s || !s->valid || !s->data || zoom < 1) return;
    int ch  = s->channels;
    int mid = y + h / 2;

    // Trim region overlay (light fill before/after trim)
    int ts_px = (sample_eff_start(s) - scroll) / zoom;
    int te_px = (sample_eff_end(s)   - scroll) / zoom;
    if (ts_px > 0 && ts_px < w)
        ui_fill(app, x, y, ts_px, h, kColorBlack);   // pre-trim: dark
    if (te_px >= 0 && te_px < w)
        ui_fill(app, x + te_px, y, w - te_px, h, kColorBlack); // post-trim: dark

    // Waveform
    for (int px = 0; px < w; px++) {
        int fs = scroll + px * zoom;
        int fe = fs + zoom;
        if (fs >= s->frames) break;
        if (fe > s->frames) fe = s->frames;

        int16_t mn = 32767, mx = -32768;
        for (int f = fs; f < fe; f++) {
            int16_t v = s->data[f * ch];
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        int y0 = mid - (int)(mx * (h / 2) / 32768);
        int y1 = mid - (int)(mn * (h / 2) / 32768);
        if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
        if (y0 < y)      y0 = y;
        if (y1 >= y + h) y1 = y + h - 1;
        app->pd->graphics->drawLine(x + px, y0, x + px, y1, 1, kColorWhite);
    }

    // Zero line
    app->pd->graphics->drawLine(x, mid, x + w - 1, mid, 1, kColorWhite);

    // Trim markers (white lines on dark overlay)
    if (ts_px >= 0 && ts_px < w)
        app->pd->graphics->drawLine(x + ts_px, y, x + ts_px, y + h - 1, 1, kColorWhite);
    if (te_px >= 0 && te_px < w)
        app->pd->graphics->drawLine(x + te_px, y, x + te_px, y + h - 1, 1, kColorWhite);

    // Loop markers (dotted pattern via every-other pixel)
    if (s->has_loop) {
        int ls_px = (s->loop_start - scroll) / zoom;
        int le_px = (s->loop_end   - scroll) / zoom;
        if (le_px <= 0) le_px = te_px;
        for (int dy = y; dy < y + h; dy += 2) {
            if (ls_px >= 0 && ls_px < w)
                app->pd->graphics->drawLine(x + ls_px, dy, x + ls_px, dy, 1, kColorWhite);
            if (le_px >= 0 && le_px < w)
                app->pd->graphics->drawLine(x + le_px, dy, x + le_px, dy, 1, kColorWhite);
        }
    }
}

static void draw_sample_editor(App* app) {
    app->pd->graphics->clear(kColorBlack); // start dark for waveform background

    int sidx = app->sed_sample;
    Sample* s = (sidx >= 0 && sidx < MAX_SAMPLES) ? &app->samples[sidx] : NULL;

    // Header
    ui_fill(app, 0, 0, DISPLAY_W, HEADER_H, kColorBlack);
    app->pd->graphics->setDrawMode(kDrawModeInverted);
    if (s && s->valid)
        ui_textf(app, 4, 3, "EDIT: %s  (%d frames)", s->name, s->frames);
    else
        ui_text(app, "EDIT: [no sample]", 4, 3);
    app->pd->graphics->setDrawMode(kDrawModeCopy);

    if (!s || !s->valid) {
        app->pd->graphics->setDrawMode(kDrawModeInverted);
        ui_text(app, "No sample loaded in this slot.", 60, 100);
        app->pd->graphics->setDrawMode(kDrawModeCopy);
        ui_footer(app, "B:BACK");
        return;
    }

    // Waveform
    draw_waveform(app, s, 0, SED_WFM_Y, DISPLAY_W, SED_WFM_H,
                  app->sed_scroll, app->sed_zoom);
    ui_rect(app, 0, SED_WFM_Y, DISPLAY_W, SED_WFM_H, kColorBlack);

    // Parameter panel
    app->pd->graphics->setDrawMode(kDrawModeCopy);
    ui_fill(app, 0, SED_PARAM_Y, DISPLAY_W, DISPLAY_H - SED_PARAM_Y - FOOTER_H, kColorWhite);
    ui_hline(app, 0, SED_PARAM_Y, DISPLAY_W);

    static const char* fnames[] =
        { "Trim Start", "Trim End  ", "Loop Start", "Loop End  ", "Loop Mode " };
    int fvals[5] = {
        s->trim_start,
        s->trim_end > 0 ? s->trim_end : s->frames,
        s->loop_start,
        s->loop_end > 0 ? s->loop_end : s->frames,
        s->has_loop
    };

    for (int f = 0; f < 5; f++) {
        int fy = SED_PARAM_Y + 2 + f * 15;
        int sel = (app->sed_field == f);
        if (sel) {
            ui_fill(app, 0, fy, DISPLAY_W - 5, 14, kColorBlack);
            app->pd->graphics->setDrawMode(kDrawModeInverted);
        }
        if (f == 4)
            ui_textf(app, 4, fy + 2, "%s : %s", fnames[f], fvals[f] ? "LOOP" : "ONE-SHOT");
        else
            ui_textf(app, 4, fy + 2, "%s : %6d  (%.3fs)",
                     fnames[f], fvals[f], (float)fvals[f] / (float)s->sample_rate);
        if (sel) app->pd->graphics->setDrawMode(kDrawModeCopy);
    }

    ui_footer(app, "UP/DN:FIELD  CRANK:ADJUST  A:PREVIEW  B:BACK");
}

// ─────────────────────────────────────────────────────────────────────────────
// RECORDER SCREEN
// ─────────────────────────────────────────────────────────────────────────────

static void draw_recorder(App* app) {
    app->pd->graphics->clear(kColorWhite);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "RECORD  slot:%02d  \"%s\"",
             app->sbr_cursor + 1, app->rec_name);
    ui_header(app, hdr);

    // State label
    static const char* states[] = { "READY", "RECORDING...", "DONE" };
    ui_textf(app, 4, 30, "Status: %s", states[app->rec_state]);

    // VU meter
    ui_text(app, "Level:", 4, 50);
    ui_rect(app, 60, 50, 200, 12, kColorBlack);
    int vu_fill = (int)(app->rec_vu * 200.0f);
    if (vu_fill > 200) vu_fill = 200;
    if (vu_fill > 0) ui_fill(app, 60, 50, vu_fill, 12, kColorBlack);

    // Duration / progress
    float dur     = (float)app->rec_frames / SAMPLE_RATE;
    float max_dur = (float)MAX_SAMPLE_FRAMES / SAMPLE_RATE;
    ui_textf(app, 4, 68, "Time:  %.2f / %.1f sec", dur, max_dur);
    ui_rect(app, 60, 82, 200, 8, kColorBlack);
    int prog = (int)(dur / max_dur * 200.0f);
    if (prog > 200) prog = 200;
    if (prog > 0) ui_fill(app, 60, 82, prog, 8, kColorBlack);

    // Waveform preview (if stopped)
    if (app->rec_state == REC_STOPPED && app->rec_buf && app->rec_frames > 0) {
        ui_fill(app, 0, 96, DISPLAY_W, 80, kColorBlack);
        int zm = app->rec_frames / DISPLAY_W + 1;
        // Inline waveform draw for rec_buf
        int mid = 96 + 40;
        for (int px = 0; px < DISPLAY_W; px++) {
            int fs = px * zm, fe = fs + zm;
            if (fs >= app->rec_frames) break;
            if (fe > app->rec_frames) fe = app->rec_frames;
            int16_t mn = 32767, mx = -32768;
            for (int f = fs; f < fe; f++) {
                if (app->rec_buf[f] < mn) mn = app->rec_buf[f];
                if (app->rec_buf[f] > mx) mx = app->rec_buf[f];
            }
            int y0 = mid - (int)(mx * 40 / 32768);
            int y1 = mid - (int)(mn * 40 / 32768);
            if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
            if (y0 < 96) y0 = 96;
            if (y1 > 175) y1 = 175;
            app->pd->graphics->drawLine(px, y0, px, y1, 1, kColorWhite);
        }
        app->pd->graphics->drawLine(0, mid, DISPLAY_W - 1, mid, 1, kColorWhite);
        ui_rect(app, 0, 96, DISPLAY_W, 80, kColorBlack);
    }

    // Save-name hint when stopped
    if (app->rec_state == REC_STOPPED)
        ui_textf(app, 4, 182, "Save as: \"%s.wav\"  A=save  B=discard", app->rec_name);

    // Footer
    if (app->rec_state == REC_IDLE)
        ui_footer(app, "A:START REC  B:BACK");
    else if (app->rec_state == REC_RECORDING)
        ui_footer(app, "A:STOP  B:CANCEL");
    else
        ui_footer(app, "A:SAVE  B:DISCARD");
}

// ─────────────────────────────────────────────────────────────────────────────
// PROJECT BROWSER SCREEN  (128 slots)
// ─────────────────────────────────────────────────────────────────────────────

#define PRJ_ROW_H   16
#define PRJ_VISIBLE ((DISPLAY_H - HEADER_H - FOOTER_H) / PRJ_ROW_H)

static void draw_project_browser(App* app) {
    app->pd->graphics->clear(kColorWhite);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "PROJECTS  %d/%d  current:%d",
             app->prj_cursor + 1, MAX_PROJECTS, app->project_idx + 1);
    ui_header(app, hdr);

    for (int i = 0; i < PRJ_VISIBLE; i++) {
        int idx = app->prj_scroll + i;
        if (idx >= MAX_PROJECTS) break;
        int y = HEADER_H + i * PRJ_ROW_H;

        int sel = (idx == app->prj_cursor);
        if (sel) {
            ui_fill(app, 0, y, DISPLAY_W - 5, PRJ_ROW_H, kColorBlack);
            app->pd->graphics->setDrawMode(kDrawModeInverted);
        }
        char marker = (idx == app->project_idx) ? '*' : ' ';
        ui_textf(app, 2, y + 3, "%c%03d: %-24s%s",
                 marker, idx + 1, app->prj_index.names[idx],
                 app->prj_index.used[idx] ? "" : "[new]");
        if (sel) app->pd->graphics->setDrawMode(kDrawModeCopy);
        ui_hline(app, 0, y + PRJ_ROW_H - 1, DISPLAY_W);
    }

    ui_scrollbar(app, DISPLAY_W - 5, HEADER_H,
                 DISPLAY_H - HEADER_H - FOOTER_H,
                 MAX_PROJECTS, PRJ_VISIBLE, app->prj_scroll);

    ui_footer(app, "A:LOAD  B:SAVE HERE  CRANK/DPAD:SCROLL");
}

// ─────────────────────────────────────────────────────────────────────────────
// PATTERN ARRANGER SCREEN
// ─────────────────────────────────────────────────────────────────────────────

static void draw_pattern_arranger(App* app) {
    app->pd->graphics->clear(kColorWhite);
    ui_header(app, "PATTERNS");

    int row_h  = 16;
    int vis    = (DISPLAY_H - HEADER_H - FOOTER_H) / row_h;
    for (int i = 0; i < vis && i < MAX_PATTERNS; i++) {
        int y = HEADER_H + i * row_h;
        Pattern* p = &app->project.patterns[i];
        int sel = (i == app->arr_cursor);
        int act = (i == app->trk_pattern);

        if (sel) {
            ui_fill(app, 0, y, DISPLAY_W, row_h, kColorBlack);
            app->pd->graphics->setDrawMode(kDrawModeInverted);
        }
        ui_textf(app, 4, y + 3, "%c%02d: %-14s  len=%-2d  %s",
                 act ? '>' : ' ',
                 i + 1,
                 p->name[0] ? p->name : "(untitled)",
                 p->length,
                 (i < app->project.num_patterns) ? "ACTIVE" : "unused");
        if (sel) app->pd->graphics->setDrawMode(kDrawModeCopy);
        ui_hline(app, 0, y + row_h - 1, DISPLAY_W);
    }

    ui_footer(app, "A:SELECT  L:ADD PAT  R:DEL LAST  B:BACK");
}

// ─────────────────────────────────────────────────────────────────────────────
// INPUT HANDLERS
// ─────────────────────────────────────────────────────────────────────────────

static void input_tracker(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held;
    Pattern* pat = &app->project.patterns[app->trk_pattern];

    if (app->trk_mode == TRKMODE_PLAY) {
        if (pushed & kButtonA) {
            app->trk_playing ^= 1;
            if (app->trk_playing) {
                app->trk_last_audio_time = 0;
                app->trk_step_clock      = 0.0f;
                app->trk_current_step    = 0;
            }
        }
        if (pushed & kButtonB)     app->trk_mode = TRKMODE_EDIT;
        if (pushed & kButtonLeft)  app->trk_pattern = (app->trk_pattern + app->project.num_patterns - 1) % app->project.num_patterns;
        if (pushed & kButtonRight) app->trk_pattern = (app->trk_pattern + 1) % app->project.num_patterns;

        // Crank → BPM
        if (!app->pd->system->isCrankDocked()) {
            app->trk_crank_accum += crank;
            while (app->trk_crank_accum >= 5.0f) {
                app->trk_crank_accum -= 5.0f;
                if (app->project.bpm < 400) { app->project.bpm++; app->project_dirty = 1; }
            }
            while (app->trk_crank_accum <= -5.0f) {
                app->trk_crank_accum += 5.0f;
                if (app->project.bpm > 20) { app->project.bpm--; app->project_dirty = 1; }
            }
        }
    } else { // TRKMODE_EDIT
        if (pushed & kButtonB)    app->trk_mode = TRKMODE_PLAY;
        if (pushed & kButtonUp) {
            if (app->trk_cursor_step > 0) app->trk_cursor_step--;
            if (app->trk_cursor_step < app->trk_scroll)
                app->trk_scroll = app->trk_cursor_step;
        }
        if (pushed & kButtonDown) {
            if (app->trk_cursor_step < pat->length - 1) app->trk_cursor_step++;
            if (app->trk_cursor_step >= app->trk_scroll + ROWS_VISIBLE)
                app->trk_scroll = app->trk_cursor_step - ROWS_VISIBLE + 1;
        }
        if (pushed & kButtonLeft  && app->trk_cursor_track > 0)            app->trk_cursor_track--;
        if (pushed & kButtonRight && app->trk_cursor_track < NUM_TRACKS-1) app->trk_cursor_track++;

        TrackerStep* ts = &pat->steps[app->trk_cursor_track][app->trk_cursor_step];

        // Crank → sample slot selection
        if (!app->pd->system->isCrankDocked()) {
            app->trk_crank_accum += crank;
            while (app->trk_crank_accum >= 15.0f) {
                app->trk_crank_accum -= 15.0f;
                if (ts->sample < MAX_SAMPLES) { ts->sample++; app->project_dirty = 1; }
            }
            while (app->trk_crank_accum <= -15.0f) {
                app->trk_crank_accum += 15.0f;
                if (ts->sample > 0) { ts->sample--; app->project_dirty = 1; }
            }
        }

        // A → preview current step
        if (pushed & kButtonA && ts->sample > 0) {
            voice_trigger(app, app->trk_cursor_track,
                          ts->sample, ts->note, ts->volume, ts->pan,
                          ts->fx == FX_REVERSE);
        }
    }
}

static void input_sample_browser(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held;
    if (pushed & kButtonB) { app->mode = MODE_TRACKER; return; }
    if (pushed & kButtonUp) {
        if (app->sbr_cursor > 0) app->sbr_cursor--;
        if (app->sbr_cursor < app->sbr_scroll) app->sbr_scroll = app->sbr_cursor;
    }
    if (pushed & kButtonDown) {
        if (app->sbr_cursor < MAX_SAMPLES - 1) app->sbr_cursor++;
        if (app->sbr_cursor >= app->sbr_scroll + SBR_VISIBLE)
            app->sbr_scroll = app->sbr_cursor - SBR_VISIBLE + 1;
    }
    if (pushed & kButtonA) {
        app->sed_sample = app->sbr_cursor;
        app->sed_field  = 0;
        Sample* s = &app->samples[app->sbr_cursor];
        app->sed_zoom   = s->valid ? ((s->frames / DISPLAY_W) + 1) : 1;
        app->sed_scroll = 0;
        app->sed_crank_accum = 0.0f;
        app->mode = MODE_SAMPLE_EDITOR;
    }
    if (!app->pd->system->isCrankDocked()) {
        app->sbr_crank_accum += crank;
        while (app->sbr_crank_accum >= 15.0f) {
            app->sbr_crank_accum -= 15.0f;
            if (app->sbr_cursor < MAX_SAMPLES - 1) {
                app->sbr_cursor++;
                if (app->sbr_cursor >= app->sbr_scroll + SBR_VISIBLE)
                    app->sbr_scroll = app->sbr_cursor - SBR_VISIBLE + 1;
            }
        }
        while (app->sbr_crank_accum <= -15.0f) {
            app->sbr_crank_accum += 15.0f;
            if (app->sbr_cursor > 0) {
                app->sbr_cursor--;
                if (app->sbr_cursor < app->sbr_scroll)
                    app->sbr_scroll = app->sbr_cursor;
            }
        }
    }
}

static void input_sample_editor(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held;
    if (pushed & kButtonB) { app->mode = MODE_SAMPLE_BROWSER; return; }

    int sidx = app->sed_sample;
    if (sidx < 0 || sidx >= MAX_SAMPLES || !app->samples[sidx].valid) return;
    Sample* s = &app->samples[sidx];

    if (pushed & kButtonUp   && app->sed_field > 0) app->sed_field--;
    if (pushed & kButtonDown && app->sed_field < 4) app->sed_field++;

    // A: preview
    if (pushed & kButtonA)
        voice_trigger(app, -1, sidx + 1, NOTE_C4, 0xFF, 128, 0);

    // Crank: adjust selected field
    if (!app->pd->system->isCrankDocked()) {
        app->sed_crank_accum += crank;
        int eff_end = sample_eff_end(s);
        // Scale step proportionally to sample length (min 1 frame)
        int unit = (s->frames / 200) + 1;
        while (app->sed_crank_accum >= 3.0f) {
            app->sed_crank_accum -= 3.0f;
            switch (app->sed_field) {
                case 0:
                    s->trim_start += unit;
                    if (s->trim_start >= eff_end - 1) s->trim_start = eff_end - 2;
                    break;
                case 1:
                    s->trim_end = eff_end + unit;
                    if (s->trim_end > s->frames) s->trim_end = s->frames;
                    if (s->trim_end <= s->trim_start + 1) s->trim_end = s->trim_start + 2;
                    break;
                case 2:
                    s->loop_start += unit;
                    if (s->loop_start >= s->frames) s->loop_start = s->frames - 1;
                    break;
                case 3: {
                    int le = (s->loop_end > 0 ? s->loop_end : s->frames) + unit;
                    if (le > s->frames) le = s->frames;
                    s->loop_end = le;
                    break;
                }
                case 4: s->has_loop = 1; break;
            }
        }
        while (app->sed_crank_accum <= -3.0f) {
            app->sed_crank_accum += 3.0f;
            switch (app->sed_field) {
                case 0:
                    s->trim_start -= unit;
                    if (s->trim_start < 0) s->trim_start = 0;
                    break;
                case 1: {
                    int te = eff_end - unit;
                    if (te <= s->trim_start + 1) te = s->trim_start + 2;
                    s->trim_end = te;
                    break;
                }
                case 2:
                    s->loop_start -= unit;
                    if (s->loop_start < 0) s->loop_start = 0;
                    break;
                case 3: {
                    int le = (s->loop_end > 0 ? s->loop_end : s->frames) - unit;
                    if (le <= s->loop_start + 1) le = s->loop_start + 2;
                    s->loop_end = le;
                    break;
                }
                case 4: s->has_loop = 0; break;
            }
        }
    }
}

static void input_recorder(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held; (void)crank;
    if (app->rec_state == REC_IDLE) {
        if (pushed & kButtonA) rec_start(app);
        if (pushed & kButtonB) app->mode = MODE_TRACKER;
    } else if (app->rec_state == REC_RECORDING) {
        if (pushed & kButtonA) rec_stop(app);
        if (pushed & kButtonB) { app->rec_state = REC_IDLE; app->rec_frames = 0; }
    } else { // REC_STOPPED
        if (pushed & kButtonA) {
            const char* nm = app->rec_name[0] ? app->rec_name : "recording";
            int slot = rec_save(app, nm);
            if (slot >= 0) {
                app->sbr_cursor = slot;
                app->mode = MODE_SAMPLE_BROWSER;
            }
        }
        if (pushed & kButtonB) { app->rec_state = REC_IDLE; app->rec_frames = 0; }
    }
}

static void input_project(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held;
    if (pushed & kButtonUp) {
        if (app->prj_cursor > 0) app->prj_cursor--;
        if (app->prj_cursor < app->prj_scroll) app->prj_scroll = app->prj_cursor;
    }
    if (pushed & kButtonDown) {
        if (app->prj_cursor < MAX_PROJECTS - 1) app->prj_cursor++;
        if (app->prj_cursor >= app->prj_scroll + PRJ_VISIBLE)
            app->prj_scroll = app->prj_cursor - PRJ_VISIBLE + 1;
    }
    if (pushed & kButtonA) { prj_load(app, app->prj_cursor); app->mode = MODE_TRACKER; }
    if (pushed & kButtonB) prj_save(app, app->prj_cursor);

    if (!app->pd->system->isCrankDocked()) {
        app->prj_crank_accum += crank;
        while (app->prj_crank_accum >= 15.0f) {
            app->prj_crank_accum -= 15.0f;
            if (app->prj_cursor < MAX_PROJECTS - 1) {
                app->prj_cursor++;
                if (app->prj_cursor >= app->prj_scroll + PRJ_VISIBLE)
                    app->prj_scroll = app->prj_cursor - PRJ_VISIBLE + 1;
            }
        }
        while (app->prj_crank_accum <= -15.0f) {
            app->prj_crank_accum += 15.0f;
            if (app->prj_cursor > 0) {
                app->prj_cursor--;
                if (app->prj_cursor < app->prj_scroll)
                    app->prj_scroll = app->prj_cursor;
            }
        }
    }
}

static void input_pattern(App* app, PDButtons pushed, PDButtons held, float crank) {
    (void)held; (void)crank;
    if (pushed & kButtonB)     { app->mode = MODE_TRACKER; return; }
    if (pushed & kButtonUp   && app->arr_cursor > 0)            app->arr_cursor--;
    if (pushed & kButtonDown && app->arr_cursor < MAX_PATTERNS - 1) app->arr_cursor++;
    if (pushed & kButtonA && app->arr_cursor < app->project.num_patterns) {
        app->trk_pattern = app->arr_cursor;
        app->mode = MODE_TRACKER;
    }
    if (pushed & kButtonLeft && app->project.num_patterns < MAX_PATTERNS) {
        app->project.num_patterns++;
        Pattern* p = &app->project.patterns[app->project.num_patterns - 1];
        if (p->length < 1) p->length = 16;
        app->project_dirty = 1;
    }
    if (pushed & kButtonRight && app->project.num_patterns > 1) {
        app->project.num_patterns--;
        if (app->trk_pattern >= app->project.num_patterns)
            app->trk_pattern = app->project.num_patterns - 1;
        app->project_dirty = 1;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// SYSTEM MENU ITEMS
// ─────────────────────────────────────────────────────────────────────────────

// Registered as a Playdate system menu option – switches top-level mode.
static void menu_mode_cb(void* ud) {
    App* app = (App*)ud;
    switch (app->mode) {
        case MODE_TRACKER:        app->mode = MODE_SAMPLE_BROWSER; break;
        case MODE_SAMPLE_BROWSER: app->mode = MODE_RECORDER;       break;
        case MODE_RECORDER:       app->mode = MODE_PROJECT;        break;
        case MODE_PROJECT:        app->mode = MODE_PATTERN;        break;
        default:                  app->mode = MODE_TRACKER;        break;
    }
}

static void menu_save_cb(void* ud) {
    App* app = (App*)ud;
    prj_save(app, app->project_idx);
}

// ─────────────────────────────────────────────────────────────────────────────
// MAIN UPDATE CALLBACK
// ─────────────────────────────────────────────────────────────────────────────

static int update(void* ud) {
    App* app = (App*)ud;

    PDButtons cur, pushed, released;
    app->pd->system->getButtonState(&cur, &pushed, &released);
    float crank = app->pd->system->getCrankChange();

    seq_update(app);

    switch (app->mode) {
        case MODE_TRACKER:        input_tracker       (app, pushed, cur, crank); break;
        case MODE_SAMPLE_BROWSER: input_sample_browser(app, pushed, cur, crank); break;
        case MODE_SAMPLE_EDITOR:  input_sample_editor (app, pushed, cur, crank); break;
        case MODE_RECORDER:       input_recorder      (app, pushed, cur, crank); break;
        case MODE_PROJECT:        input_project       (app, pushed, cur, crank); break;
        case MODE_PATTERN:        input_pattern       (app, pushed, cur, crank); break;
    }

    switch (app->mode) {
        case MODE_TRACKER:        draw_tracker         (app); break;
        case MODE_SAMPLE_BROWSER: draw_sample_browser  (app); break;
        case MODE_SAMPLE_EDITOR:  draw_sample_editor   (app); break;
        case MODE_RECORDER:       draw_recorder        (app); break;
        case MODE_PROJECT:        draw_project_browser (app); break;
        case MODE_PATTERN:        draw_pattern_arranger(app); break;
    }

    app->frame_counter++;
    return 1;
}

// ─────────────────────────────────────────────────────────────────────────────
// INITIALISATION
// ─────────────────────────────────────────────────────────────────────────────

static void app_init(App* app, PlaydateAPI* pd) {
    memset(app, 0, sizeof(App));
    app->pd = pd;
    g_pd    = pd;

    const char* err;
    app->font_body   = pd->graphics->loadFont("/System/Fonts/Roobert-10-Bold.pft",   &err);
    app->font_header = pd->graphics->loadFont("/System/Fonts/Asheville-Sans-14-Bold.pft", &err);
    if (app->font_body) pd->graphics->setFont(app->font_body);

    // Default project
    app->project.bpm          = 120;
    app->project.num_patterns = 1;
    app->project.patterns[0].length = 16;
    memcpy(app->project.name, "New Project", 12);

    app->rec_state = REC_IDLE;
    memcpy(app->rec_name, "recording", 10);
    app->sed_zoom  = 1;

    // Ensure data directories exist
    pd->file->mkdir("samples");
    pd->file->mkdir("projects");

    // Load project index, then restore last project
    prj_index_load(app);
    if (app->prj_index.used[0])
        prj_load(app, 0);

    // Scan for any WAV files already in samples/
    sample_scan_dir(app);

    // Register audio source (stereo output)
    app->audio_source = pd->sound->addSource(audio_callback, app, 1);

    // Microphone callback for recording
    pd->sound->setMicCallback(mic_callback, app, 0);

    // System menu items
    pd->system->addMenuItem("Switch Mode", menu_mode_cb, app);
    pd->system->addMenuItem("Save Project", menu_save_cb, app);

    pd->system->logToConsole("pd_sample_tracker ready");
}

// ─────────────────────────────────────────────────────────────────────────────
// ENTRY POINT
// ─────────────────────────────────────────────────────────────────────────────

int eventHandler(PlaydateAPI* pd, PDSystemEvent event, uint32_t arg) {
    (void)arg;

    if (event == kEventInit) {
        App* app = pd->system->realloc(NULL, sizeof(App));
        if (!app) { pd->system->error("OOM: cannot allocate App"); return 1; }
        g_app = app;
        app_init(app, pd);
        pd->system->setUpdateCallback(update, app);
        pd->display->setRefreshRate(30.0f);

    } else if (event == kEventTerminate) {
        if (g_app) {
            if (g_app->project_dirty)
                prj_save(g_app, g_app->project_idx);
            for (int i = 0; i < MAX_SAMPLES; i++) free_sample(g_app, i);
            if (g_app->rec_buf) pd->system->realloc(g_app->rec_buf, 0);
            pd->system->realloc(g_app, 0);
            g_app = NULL;
        }

    } else if (event == kEventPause) {
        // Auto-save on pause so progress is not lost
        if (g_app && g_app->project_dirty)
            prj_save(g_app, g_app->project_idx);
    }

    return 0;
}
