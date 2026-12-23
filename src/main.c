/*
 * Kretsa: two decks, a mixer and a library on the Saturn.
 *
 * deck.c streams and plays from the VBlank interrupt; ui.c draws; this file
 * loads things and turns the pad into actions. Pad 1:
 *   D-pad  moves the cursor        C  click, or hold and drag a fader
 *   A      start/stop the active deck at its nearest cue point
 *   B      switch the active deck (its letter is lit)
 *   L/R    platter nudge, slower/faster, while the active deck isn't synced;
 *          stopped: move it by a millisecond
 *   X      held while clicking a hot cue: removes it
 * Built with KRETSA_SELFTEST, it plays a fixed script instead (see
 * selftest()), for tools/verify_playback.py to check against a recording.
 */
#include <yaul.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cues.h"
#include "deck.h"
#include "dsp.h"
#include "irq.h"
#include "trackdb.h"
#include "ui.h"

/* Low work RAM, 1 MB */
#define DB_BUFFER       ((uint8_t *)LWRAM(0x00000))     /* TRACKS.DB: 511 tracks */
#define DB_BYTES        0x40000U
#define THUMB_BUFFER    ((uint8_t *)LWRAM(0x40000))
#define THUMB_BYTES     0x18000U
#define WFM_BUFFER(d)   ((uint8_t *)LWRAM(0x58000 + (d) * 0x50000))  /* 27 min each */
#define WFM_BYTES       0x50000U
#define COVER_BUFFER(d) ((uint8_t *)LWRAM(0xF8000 + (d) * 0x1000))
#define UI_BIN_BUFFER   THUMB_BUFFER                    /* before the thumbs load */

#define XFADE_MAX 32
#define VOLUME_MAX 140                 /* channel fader: this far down is off */
#define NUDGE_X100 300                 /* platter nudge: 3 % faster or slower */

void bench_run(uint32_t fad);

static cdfs_filelist_t filelist;
static deck_t deck_a, deck_b;
static deck_t *const decks[2] = { &deck_a, &deck_b };
static ui_state_t ui = {
        .deck = { &deck_a, &deck_b }, .xfade_max = XFADE_MAX, .cursor_x = 352, .cursor_y = 240
};
static uint8_t xfade = XFADE_MAX / 2;  /* 0 = all A, 16 = all B */
static volatile uint32_t vblanks;

static const cdfs_filelist_entry_t *find_entry(const char *name)
{
        for (uint32_t i = 0; i < filelist.entries_count; i++) {
                if (strcmp(filelist.entries[i].name, name) == 0) {
                        return &filelist.entries[i];
                }
        }
        return NULL;
}

/* Read a file from the current directory listing. */
static bool read_file(const char *name, void *dst, uint32_t max)
{
        const cdfs_filelist_entry_t *e = find_entry(name);
        return e != NULL && e->size <= max && deck_cd_read(e->starting_fad, dst, e->size);
}

static void show(void)
{
        vdp2_sync();
        vdp2_sync_wait();
}

static void __noreturn stop(const char *message)
{
        ui_notice(message);
        for (;;) show();
}

static const trackdb_header_t *load_library(void)
{
        const cdfs_filelist_entry_t *dir = find_entry("TRACKS");
        if (dir == NULL || dir->type != CDFS_ENTRY_TYPE_DIRECTORY) {
                return NULL;
        }
        const cdfs_filelist_entry_t entry = *dir;
        cdfs_filelist_read(&filelist, entry);
        if (!read_file("TRACKS.DB", DB_BUFFER, DB_BYTES)) {
                return NULL;
        }
        const trackdb_header_t *h = (const trackdb_header_t *)DB_BUFFER;
        if (memcmp(h->magic, TRACKDB_MAGIC, 8) != 0 || h->version != TRACKDB_VERSION ||
            h->record_size != TRACKDB_RECORD_SIZE || h->count == 0) {
                return NULL;
        }
        return h;
}

static const trackdb_record_t *track_at(const trackdb_header_t *h, uint32_t i)
{
        return (const trackdb_record_t *)(h + 1) + i;
}

/* Load a track onto a deck: audio first, then its waveform and cover. */
/* Channel faders and crossfader together set each deck's level. The
 * crossfader keeps each side at full level up to the centre, then fades. */
static void levels_set(void)
{
        static const uint8_t fade_tl[XFADE_MAX / 2 + 1] = {     /* 0.375 dB steps */
                0, 1, 3, 5, 7, 9, 12, 15, 18, 22, 26, 31, 37, 45, 56, 75, DECK_TL_OFF
        };
        for (uint8_t i = 0; i < 2; i++) {
                const int32_t past = i ? XFADE_MAX / 2 - xfade : xfade - XFADE_MAX / 2;
                const uint32_t v = ui.volume[i];
                const uint32_t tl = fade_tl[past > 0 ? past : 0] + (v >= VOLUME_MAX ? DECK_TL_OFF : v * v / 200);
                deck_fader_set(decks[i], (uint8_t)(tl > DECK_TL_OFF ? DECK_TL_OFF : tl));
        }
}

static void __unused xfade_set(uint8_t x)
{
        xfade = x;
        levels_set();
}

/* Pass the mixer's knobs and kill switches on to the sound chip. */
static void __unused knobs_set(uint8_t i)
{
        static const uint8_t to[UI_KNOBS] = { [UI_HI] = DSP_HI, [UI_MID] = DSP_MID, [UI_LOW] = DSP_LOW,
                [UI_FILTER] = DSP_FILTER };

        /* GAIN: +-12 dB in 0.375 dB steps */
        deck_trim_set(decks[i], (int8_t)(ui.knob[i][UI_GAIN] / 2));
        for (uint8_t k = UI_HI; k < UI_KNOBS; k++) {
                dsp_set(i, to[k], ui.kill[i][k] ? -64 : ui.knob[i][k]);
        }
}

/* ------------------------------------------------------------------ effects
 * Each effect remembers its knobs, per deck. */
#define FX_MAX 8
static int8_t fx_knobs[2][FX_MAX][FX_KNOBS];

static void fx_show(uint8_t i, uint8_t type)
{
        ui.fx_type[i] = type;
        memcpy(ui.fx_knob[i], fx_knobs[i][type], FX_KNOBS);
        for (uint8_t k = 0; k < FX_KNOBS; k++) fx_knob(i, k, fx_knobs[i][type][k]);
        fx_select(i, type);
}

static void __unused fx_turn(uint8_t i, uint8_t k, int8_t v)
{
        fx_knobs[i][ui.fx_type[i]][k] = ui.fx_knob[i][k] = v;
        fx_knob(i, k, v);
}

static void __unused fx_onoff(uint8_t i, bool on)
{
        ui.fx_on[i] = on;
        fx_switch(i, on);
}

static void fx_setup(void)
{
        assert(fx_count() <= FX_MAX);
        for (uint8_t i = 0; i < 2; i++) {
                for (uint8_t t = 0; t < fx_count(); t++) {
                        for (uint8_t k = 0; k < FX_KNOBS; k++) fx_knobs[i][t][k] = fx_knob_start(t, k);
                }
                fx_show(i, i);                     /* ECHO, REVERB */
        }
}

/* ------------------------------------------------------------------ messages */
static uint32_t notice_until;

static void __printflike(1, 2) notify(const char *fmt, ...)
{
        char s[96];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s, sizeof(s), fmt, ap);
        va_end(ap);
        ui_notice(s);
        notice_until = vblanks + 180;
}

static void __unused fx_notify(uint8_t i, uint8_t k)
{
        const char *step = fx_step_name(ui.fx_type[i], k, ui.fx_knob[i][k]);
        if (step != NULL) {
                notify("FX%u %s  %s: %s", i + 1, fx_name(ui.fx_type[i]), fx_knob_name(ui.fx_type[i], k), step);
        } else {
                notify("FX%u %s  %s: %d %c", i + 1, fx_name(ui.fx_type[i]), fx_knob_name(ui.fx_type[i], k),
                    (ui.fx_knob[i][k] + 64) * 100 / 128, '%');
        }
}

/* Start of the cue, loop or grid marker nearest to where the deck is. */
static uint32_t __unused nearest_cue(const deck_t *d)
{
        const int32_t pos = (int32_t)deck_position(d);
        int32_t best = d->track->grid_frame > 0 ? d->track->grid_frame : 0;

        for (uint32_t i = 0; i < d->track->cue_count; i++) {
                const int32_t at = (int32_t)d->track->cues[i].start_frame;
                if (abs(at - pos) < abs(best - pos)) best = at;
        }
        return (uint32_t)best;
}

/* A new track is on its way to the deck (or a far jump: then not `loading`) */
static bool jumping(uint8_t i);
static bool __unused loading(uint8_t i)
{
        return decks[i]->next.track != NULL && !jumping(i);
}

/* ------------------------------------------------------------------ sync
 * One deck can follow the other: ui.synced[i] means deck i follows. Its tempo
 * is matched, starts and jumps land on the beat, and deck_follow() holds it
 * there. Either deck may jump: both keep the beats together. */

/* The deck to line up with when starting or moving deck i, or NULL. */
static const deck_t * __attribute__((unused)) beat_ref(uint8_t i)
{
        return (ui.synced[0] || ui.synced[1]) ? decks[i ^ 1] : NULL;
}


static void sync_off(void)
{
        for (uint8_t i = 0; i < 2; i++) {
                ui.synced[i] = false;
                deck_bend_set(decks[i], 0);
        }
}

static void __unused sync_on(uint8_t i)
{
        deck_t *d = decks[i], *m = decks[i ^ 1];

        sync_off();
        ui.master = i ^ 1;
        if (!deck_match_tempo(d, m)) {
                notify("Can't sync: the tempos are more than 8 %c apart", '%');
                return;
        }
        ui.synced[i] = true;
        if (!deck_can_align(d, m)) {
                notify("Tempo synced. One of the tracks has no beatgrid, so the beats aren't");
        } else if (d->playing && m->playing) {
                deck_start(d, deck_position(d), m);
        }
}

/* Once per frame: hold the follower on the beat. */
static void sync_update(void)
{
        for (uint8_t i = 0; i < 2; i++) {
                deck_t *d = decks[i], *m = decks[i ^ 1];
                if (!ui.synced[i]) continue;
                if (!deck_match_tempo(d, m)) {
                        sync_off();
                        notify("Sync off: the tempos are more than 8 %c apart", '%');
                } else if (!loading(i)) {
                        const int32_t e = deck_beat_error(d, m);
                        if (e > 2000 || e < -2000) {       /* 45 ms: too far to steer */
                                if (!jumping(i)) deck_start(d, deck_position(d), m);
                        } else {
                                deck_follow(d, m);
                        }
                }
        }
}
/* ------------------------------------------------------------------ loops
 * Ends snap to the beatgrid, so a loop keeps time with the other deck. */
static uint32_t loop_in_at[2];

static void no_loop(void)
{
        notify("No room for that loop: up to 25 seconds, inside the track");
}

static void __unused loop_go(uint8_t i, uint32_t start, uint32_t end)
{
        if (!deck_loop_set(decks[i], start, end)) no_loop();
}

/* Loop buttons: this many half beats from the nearest beat. While a loop runs
 * they change its length; the one that is lit ends it. */
static void __unused loop_beats(uint8_t i, uint32_t half_beats)
{
        deck_t *d = decks[i];
        const uint32_t len = deck_half_beats(d, half_beats);

        if (len == 0) {
                notify("This track's tempo isn't known: use IN and OUT");
        } else if (d->loop.on && deck_loop_half_beats(d) == half_beats) {
                deck_loop_off(d);
        } else {
                const uint32_t start = d->loop.on ? d->loop.start : deck_nearest_beat(d, deck_position(d));
                loop_go(i, start, start + len);
        }
}

static void __unused loop_in(uint8_t i)
{
        deck_t *d = decks[i];

        deck_loop_off(d);
        loop_in_at[i] = deck_nearest_beat(d, deck_position(d));
        deck_loop_hold(d, loop_in_at[i]);
        notify("The loop starts here. Click OUT to close it");
}

static void __unused loop_out(uint8_t i)
{
        deck_t *d = decks[i];

        if (d->loop.on) {
                deck_loop_off(d);
        } else if (!deck_held(d)) {
                notify("Click IN first, then OUT up to 25 seconds later");
        } else {
                const uint32_t start = loop_in_at[i], pos = deck_position(d), beat = deck_half_beats(d, 2);
                uint32_t end = deck_nearest_beat(d, pos);
                if (pos + beat < start) {
                        notify("The deck is before the loop's start: click IN again");
                        return;
                }
                if (end < start + DECK_LOOP_MIN) end = start + (beat != 0 ? beat : DECK_LOOP_MIN);
                loop_go(i, start, end);
        }
}

/* ------------------------------------------------------------------ jumps
 * Audio that is in the cart plays at once, hot cues included. Anything
 * further away is read in the background while the deck plays on where it is, and then it jumps. */
static struct {
        bool on, play;
        uint32_t frame, loop;              /* loop: length to loop from there, 0 = none */
} jumps[2];

/* What a jump keeps time with: the other deck if they are synced, else the
 * beat this deck is on now, so a mix matched by hand stays matched. */
static const deck_t *jump_ref(uint8_t i)
{
        const deck_t *o = beat_ref(i);
        if (o != NULL && o->playing && deck_can_align(decks[i], o)) return o;
        return decks[i]->playing ? decks[i] : NULL;
}

static bool jumping(uint8_t i)
{
        return jumps[i].on;
}

static void jump_now(uint8_t i)
{
        deck_t *d = decks[i];

        jumps[i].on = false;
        if (jumps[i].play) {
                if (!deck_start_loop(d, jumps[i].frame, jumps[i].loop, jump_ref(i)) && jumps[i].loop != 0) no_loop();
        } else {
                deck_seek(d, jumps[i].frame);
                if (jumps[i].loop != 0) loop_go(i, jumps[i].frame, jumps[i].frame + jumps[i].loop);
        }
}

static void jump_cancel(uint8_t i)
{
        if (jumps[i].on) deck_load_cancel(decks[i]);
        jumps[i].on = false;
}

static void __unused jump(uint8_t i, uint32_t frame, bool play, uint32_t loop)
{
        jump_cancel(i);
        jumps[i].frame = frame;
        jumps[i].play = play;
        jumps[i].loop = loop;
        if (deck_has(decks[i], frame) || deck_cue_enter(decks[i], frame)) {
                jump_now(i);
        } else {
                jumps[i].on = true;
                deck_jump_begin(decks[i], frame);
        }
}

/* Jump to a hot cue; a stored loop starts looping. */
static bool __unused hotcue(uint8_t i, int8_t n)
{
        const deck_t *d = decks[i];

        for (uint32_t k = 0; k < d->track->cue_count; k++) {
                const trackdb_cue_t *q = &d->track->cues[k];
                if (q->hotcue != n) continue;
                jump(i, q->start_frame, d->playing, q->type == CUE_TYPE_LOOP ? q->length_frames : 0);
                return true;
        }
        return false;
}
/* ------------------------------------------------------------------ scrubbing
 * A stopped deck follows the hand. The audio is made ready when that lets go. */
static bool scrubbing[2];

static void __printflike(3, 4) notify_at(uint32_t frame, uint8_t i, const char *fmt, ...)
{
        char s[48];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s, sizeof(s), fmt, ap);
        va_end(ap);
        const uint32_t ms = (uint32_t)((uint64_t)frame * 1000 / 44100);
        notify("Deck %c: %s %lu:%02lu.%03lu", i ? 'B' : 'A', s, ms / 60000, ms / 1000 % 60, ms % 1000);
}

static bool stopped(uint8_t i)
{
        return decks[i]->track != NULL && !decks[i]->playing && !decks[i]->launch_set;
}

static void __unused scrub(uint8_t i, int32_t frame)
{
        deck_t *d = decks[i];

        if (!stopped(i) || (d->next.track != NULL && !jumps[i].on)) return;
        jump_cancel(i);
        if (frame < 0) frame = 0;
        if (frame >= (int32_t)d->frames) frame = (int32_t)d->frames - 1;
        deck_scrub(d, (uint32_t)frame);
        scrubbing[i] = true;
        notify_at((uint32_t)frame, i, "at");
}

static void __unused scrub_end(uint8_t i)
{
        if (!scrubbing[i]) return;
        scrubbing[i] = false;
        if (stopped(i) && decks[i]->next.track == NULL) jump(i, deck_position(decks[i]), false, 0);
}

/* ------------------------------------------------------------------ own cues */
static uint32_t cues_save_at;              /* VBlank to save them at, 0 = no need */

static void cues_edited(uint8_t i, uint8_t n)
{
        const trackdb_record_t *t = decks[i]->track;

        for (uint8_t k = 0; k < 2; k++) {          /* both decks may have this track */
                if (decks[k]->track != t) continue;
                deck_cue_changed(decks[k], n);
                ui_deck_cues(k);
        }
        if (cues_changed(t) == CUES_FULL) notify("No room to keep more cues: this one lasts until you switch off");
        else cues_save_at = (vblanks + 120) | 1;   /* after a few more, perhaps */
}

/* Store where the deck is, or the loop it is in. On the beat if it is playing,
 * exactly there if it is stopped. */
static void __unused cue_set(uint8_t i, uint8_t n)
{
        deck_t *d = decks[i];
        trackdb_record_t *t = (trackdb_record_t *)(uintptr_t)d->track;     /* the library is in work RAM */

        if (jumps[i].on) return;                   /* not there yet */
        if (t->cue_count >= TRACKDB_MAX_CUES) {
                notify("This track can't hold more cues");
                return;
        }
        trackdb_cue_t q = { .type = CUE_TYPE_CUE, .hotcue = (int8_t)n };
        if (d->loop.on) {
                q.type = CUE_TYPE_LOOP;
                q.start_frame = d->loop.start;
                q.length_frames = d->loop.end - d->loop.start;
        } else {
                q.start_frame = d->playing ? deck_nearest_beat(d, deck_position(d)) : deck_position(d);
        }
        t->cues[t->cue_count++] = q;
        notify_at(q.start_frame, i, "%s %u set at", d->loop.on ? "loop" : "hot cue", n + 1);
        cues_edited(i, n);
}

static void __unused cue_remove(uint8_t i, uint8_t n)
{
        trackdb_record_t *t = (trackdb_record_t *)(uintptr_t)decks[i]->track;
        bool found = false;

        for (uint32_t k = 0; k < t->cue_count; ) {
                if (t->cues[k].hotcue != (int8_t)n) {
                        k++;
                        continue;
                }
                found = true;
                if (t->cues[k].type == CUE_TYPE_GRID) {
                        t->cues[k++].hotcue = -1;          /* still marks the beat */
                } else {
                        t->cue_count--;
                        memmove(&t->cues[k], &t->cues[k + 1], (t->cue_count - k) * sizeof(t->cues[0]));
                }
        }
        if (!found) return;
        notify("Deck %c: hot cue %u removed", i ? 'B' : 'A', n + 1);
        cues_edited(i, n);
}

static void __unused cues_update(void)
{
        for (uint8_t i = 0; i < 2; i++) deck_cues_update(decks[i]);
        if (cues_save_at == 0 || (int32_t)(vblanks - cues_save_at) < 0) return;
        cues_save_at = 0;
        const enum cues_result r = cues_save();
        if (r == CUES_FULL) notify("Backup memory is full: your cues last until you switch off");
        else if (r != CUES_OK) notify("Can't write to backup memory: your cues last until you switch off");
}

/* ------------------------------------------------------------------ loading
 * In the background: the old track plays on until the new one's first seconds
 * are in, then the deck switches over. Waveform and cover follow. */
static struct {
        cd_file_t wfm, cover;
        bool waits_wfm, waits_cover;
        uint32_t begun;
        uint32_t audio_v, wfm_v, cover_v;  /* VBlanks each took, from the request */
} loads[2];

static const cdfs_filelist_entry_t *track_file(const trackdb_record_t *t, const char *ext, uint32_t max)
{
        char name[16];
        snprintf(name, sizeof(name), "%.8s.%s", t->base, ext);
        const cdfs_filelist_entry_t *e = find_entry(name);
        return (e != NULL && e->size <= max) ? e : NULL;
}

static bool load_begin(uint8_t i, const trackdb_record_t *t)
{
        const cdfs_filelist_entry_t *adp = track_file(t, "ADP", UINT32_MAX);
        if (adp == NULL) {
                notify("That track's audio file is missing from the disc");
                return false;
        }
        jump_cancel(i);
        loads[i].begun = vblanks;
        deck_load_begin(decks[i], t, adp->starting_fad);
        return true;
}

/* Once per frame: take whatever has arrived. */
static void load_update(void)
{
        for (uint8_t i = 0; i < 2; i++) {
                deck_t * const d = decks[i];

                if (jumps[i].on && deck_load_ready(d)) {
                        deck_load_commit(d);
                        jump_now(i);
                } else if (deck_load_ready(d)) {
                        const bool resume = d->playing || d->launch_set, linked = ui.synced[0] || ui.synced[1];

                        cd_file_cancel(&loads[i].wfm);
                        cd_file_cancel(&loads[i].cover);
                        deck_load_commit(d);
                        /* The new track joins the other deck's tempo, even if this
                         * deck was leading: that one shouldn't change speed. */
                        sync_off();
                        if (linked) {
                                ui.master = i ^ 1;
                                ui.synced[i] = deck_match_tempo(d, decks[i ^ 1]);
                                if (!ui.synced[i]) notify("Sync off: the tempos are more than 8 %c apart", '%');
                        }
                        if (resume) deck_start(d, 0, beat_ref(i));
                        else deck_seek(d, 0);
                        loads[i].audio_v = vblanks - loads[i].begun;
                        ui_deck_loaded(i);

                        const cdfs_filelist_entry_t *w = track_file(d->track, "WFM", WFM_BYTES);
                        const cdfs_filelist_entry_t *c = track_file(d->track, "CVP", UI_COVER_BYTES);
                        if (c != NULL && c->size != UI_COVER_BYTES) c = NULL;      /* from an older converter */
                        loads[i].waits_wfm = w != NULL;
                        loads[i].waits_cover = c != NULL;
                        if (c != NULL) cd_file_request(&loads[i].cover, c->starting_fad, COVER_BUFFER(i), c->size);
                        else ui_deck_cover(i, NULL);
                        if (w != NULL) cd_file_request(&loads[i].wfm, w->starting_fad, WFM_BUFFER(i), w->size);
                }
                if (loads[i].waits_wfm && loads[i].wfm.done) {
                        loads[i].waits_wfm = false;
                        loads[i].wfm_v = vblanks - loads[i].begun;
                        ui_deck_waveform(i, WFM_BUFFER(i));
                }
                if (loads[i].waits_cover && loads[i].cover.done) {
                        loads[i].waits_cover = false;
                        loads[i].cover_v = vblanks - loads[i].begun;
                        ui_deck_cover(i, COVER_BUFFER(i));
                }
        }
}

#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST != 3
#define SCRIPTED 1             /* the script drives the decks, not the pad */
/* Fixed scripts on the VBlank clock (60 Hz); verify_playback.py knows them.
 * KRETSA_SELFTEST=1, one deck:
 *   0 s   A plays T000 from 0:00     10 s  +6 %       20 s  -6 %
 *   30 s  pitch 0, seek to 2:00      40 s  pause      42 s  play
 * KRETSA_SELFTEST=2, two decks:
 *   0 s   A plays T000 from 0:00, B plays T001 from 1:00, crossfader all A
 *   10 s  crossfader all B
 *   20 s  B syncs to A, crossfader centre (both)
 *   25 s  crossfader all A in even seconds, all B in odd ones
 *   35 s  A +2 %, B follows          45 s  B jumps to 1:30, on the beat
 * KRETSA_SELFTEST=4, loading: A plays T000 from 0:00 and B T001, in sync; every
 *   6 s from 4 s on, the next track is loaded on B. Crossfader all A until 21 s,
 *   then all B. Timings in the status bar.
 * KRETSA_SELFTEST=5, EQ: A plays T000 from 1:00; every 4 s the next setting in
 *   eq_script. tools/verify_eq.py compares with the simulated filters.
 * KRETSA_SELFTEST=6, loops: see loop_script; tools/verify_loops.py checks it.
 * KRETSA_SELFTEST=7, jumps: see loop_script; tools/verify_jumps.py checks it.
 * KRETSA_SELFTEST=8, effects: A plays T000 from 1:00; from 4 s, every 8 s the
 *   next one in fx_script, switched off again after 5 s. From 68 s one stays on
 *   while its type, then the echo's time, changes every second.
 *   tools/verify_fx.py checks it. 9 = the same on deck B.
 * KRETSA_SELFTEST=3 scripts button presses instead: see pad_script().      */
#if KRETSA_SELFTEST == 5
static const int8_t eq_script[][4] = {     /* low, mid, hi, filter */
        { 0, 0, 0, 0 }, { -64, 0, 0, 0 }, { 0, -64, 0, 0 }, { 0, 0, -64, 0 }, { 32, -20, 10, 0 },
        { 0, 0, 0, -16 }, { 0, 0, 0, -40 }, { 0, 0, 0, 20 }, { 0, 0, 0, 44 }, { 0, 0, 0, 0 }
};
#endif

#if KRETSA_SELFTEST == 8 || KRETSA_SELFTEST == 9
#define FX_TESTED (KRETSA_SELFTEST - 8)    /* the deck */
static const struct { uint8_t type; int8_t knob[3]; } fx_script[] = {  /* in the order of tools/dsp/fx.py */
        { 0, { 32, 0, 0 } }, { 1, { 64, 0, -20 } }, { 2, { 64, 0, 20 } }, { 3, { 64, -16, 24 } },
        { 4, { 48, 0, 32 } }, { 5, { 10, 0, 16 } }, { 6, { 64, 32, 0 } }, { 7, { 64, -16, 64 } }
};
#endif

#if KRETSA_SELFTEST == 6 || KRETSA_SELFTEST == 7
/* A plays T000 from 1:00, alone; at 36 s B (T001, from 1:00) syncs to it and is
 * the one heard. Actions: n > 0 = loop button n (half beats), or: */
enum { T_IN = -1, T_OUT = -2, T_B = -3, T_HEAR = -4, T_CUE = -5, T_SYNC = -6, T_FREE = -7, T_JUMP_A = -8, T_FAR = -9,
        T_HOT = -20 /* and up: hot cue 1, 2 ... */ };
static const struct { uint8_t at, deck; int8_t act; } loop_script[] = {
#if KRETSA_SELFTEST == 7   /* hot cues come from the cart, T_FAR (3:20, no cue) from the disc */
        { 4, 1, T_B },
        { 10, 1, T_HOT + 1 }, { 20, 1, T_HOT + 4 }, { 30, 1, T_HOT + 7 }, { 40, 1, T_HOT + 4 },
        { 50, 1, T_HOT + 4 },                                               /* still in the cart */
        { 56, 1, T_HOT + 7 }, { 57, 1, T_HOT + 4 }, { 58, 1, T_HOT + 1 }, { 59, 1, T_HOT + 3 },
        { 70, 1, T_FREE }, { 72, 1, T_HOT + 1 }, { 82, 1, T_HOT + 4 }, { 92, 1, T_HOT + 4 },
        { 100, 1, T_SYNC }, { 106, 0, T_JUMP_A }, { 116, 0, T_HEAR },       /* the leading deck jumps */
        { 124, 1, T_HEAR }, { 125, 1, T_FAR }, { 134, 1, T_FREE }, { 135, 1, T_HOT + 7 }, { 144, 1, T_FAR }
};
#else
        { 4, 0, 8 },            /* 4 beats ... */
        { 10, 0, 1 },           /* ... cut to a half ... */
        { 13, 0, 16 },          /* ... grown to 8 ... */
        { 21, 0, 16 },          /* ... and ended */
        { 24, 0, T_IN }, { 27, 0, T_OUT }, { 33, 0, T_OUT },
        { 36, 1, T_B },
        { 40, 1, 8 }, { 47, 1, 1 }, { 52, 1, 1 },
        /* long ones, both decks at once: is it all still in the cart? */
        { 57, 1, 64 }, { 58, 0, T_HEAR }, { 58, 0, T_IN }, { 83, 0, T_OUT },
        { 120, 1, T_HEAR }, { 140, 1, T_CUE }   /* ... and one the cart doesn't hold yet */
};
#endif
#endif

static void selftest(void)
{
        static uint8_t step;
        const uint32_t t = vblanks;

#if KRETSA_SELFTEST == 1
        switch (step) {
        case 0: if (t >= 60 * 10) { deck_pitch_set(&deck_a, 600); step++; } break;
        case 1: if (t >= 60 * 20) { deck_pitch_set(&deck_a, -600); step++; } break;
        case 2: if (t >= 60 * 30) { deck_pitch_set(&deck_a, 0); deck_seek(&deck_a, 44100 * 120); step++; } break;
        case 3: if (t >= 60 * 40) { deck_pause(&deck_a); step++; } break;
        case 4: if (t >= 60 * 42) { deck_play(&deck_a); step++; } break;
        default: break;
        }
#elif KRETSA_SELFTEST == 5
        if (t >= 240U * step && step < sizeof(eq_script) / sizeof(eq_script[0])) {
                const int8_t *e = eq_script[step++];
                ui.knob[0][UI_LOW] = e[0];
                ui.knob[0][UI_MID] = e[1];
                ui.knob[0][UI_HI] = e[2];
                ui.knob[0][UI_FILTER] = e[3];
                knobs_set(0);
        }
#elif KRETSA_SELFTEST == 8 || KRETSA_SELFTEST == 9
        if (step < 2 * sizeof(fx_script) / sizeof(fx_script[0]) && t >= 60U * (4 + 8 * (step / 2) + ((step & 1) ? 5 : 0))) {
                if (step & 1) {
                        fx_onoff(FX_TESTED, false);
                } else {
                        fx_show(FX_TESTED, fx_script[step / 2].type);
                        for (uint8_t k = 0; k < FX_KNOBS; k++) fx_turn(FX_TESTED, k, fx_script[step / 2].knob[k]);
                        fx_onoff(FX_TESTED, true);
                }
                step++;
        } else if (step >= 16 && step < 28 && t >= 60U * (68 + step - 16)) {
                const uint8_t n = (uint8_t)(step++ - 16);
                if (n < 9) fx_show(FX_TESTED, n & 7);
                else if (n < 11) fx_turn(FX_TESTED, 1, n == 9 ? -32 : 32);
                if (n == 0 || n == 11) fx_onoff(FX_TESTED, n == 0);
        }
#elif KRETSA_SELFTEST == 6 || KRETSA_SELFTEST == 7
        if (step < sizeof(loop_script) / sizeof(loop_script[0]) && t >= 60U * loop_script[step].at) {
                const uint8_t i = loop_script[step].deck;
                const int8_t act = loop_script[step++].act;
                if (act == T_IN) loop_in(i);
                else if (act == T_OUT) loop_out(i);
                else if (act == T_HEAR) xfade_set(i ? XFADE_MAX : 0);
                else if (act == T_CUE) hotcue(i, 4);
                else if (act == T_FREE) sync_off();
                else if (act == T_SYNC) sync_on(i);
                else if (act == T_JUMP_A) jump(0, 44100 * 200, true, 0);
                else if (act == T_FAR) jump(i, 44100 * 200, true, 0);
                else if (act < T_FAR) hotcue(i, (int8_t)(act - T_HOT));
                else if (act == T_B) {
                        sync_on(1);
                        jump(1, 44100 * 60, true, 0);
                        xfade_set(XFADE_MAX);
                } else loop_beats(i, (uint32_t)act);
        }
#elif KRETSA_SELFTEST == 4
        if (t >= 60U * (4 + 6 * step) && step < 10) {
                step++;
                load_begin(1, track_at(ui.db, (1 + step) % ui.db->count));
        }
        if (t >= 60 * 21 && xfade == 0) xfade_set(XFADE_MAX);
#else
        switch (step) {
        case 0: if (t >= 60 * 10) { xfade_set(XFADE_MAX); step++; } break;
        case 1: if (t >= 60 * 20) { sync_on(1); xfade_set(XFADE_MAX / 2); step++; } break;
        case 2: if (t >= 60 * 35) { deck_pitch_set(&deck_a, 200); step++; } break;
        case 3: if (t >= 60 * 45) { deck_start(&deck_b, 44100 * 90, &deck_a); step++; } break;
        default: break;
        }
        if (t >= 60 * 25) {                /* one deck at a time, a second each */
                const uint8_t x = ((t / 60) & 1) ? XFADE_MAX : 0;
                if (x != xfade) xfade_set(x);
        }
#endif
}
#else
static smpc_peripheral_digital_t pad;

/* Written by the VBlank handler, so the cursor and clicks never wait for the
 * main program. */
static volatile int16_t cursor_x = 352, cursor_y = 240;
static volatile uint16_t pad_taps;             /* buttons pressed since last read */
static volatile int16_t click_x, click_y;      /* cursor when C went down */

enum { B_RIGHT = 0x8000, B_LEFT = 0x4000, B_DOWN = 0x2000, B_UP = 0x1000, B_START = 0x0800,
       B_A = 0x0400, B_C = 0x0200, B_B = 0x0100, B_R = 0x0080, B_X = 0x0040, B_Y = 0x0020, B_Z = 0x0010, B_L = 0x0008 };

#ifdef KRETSA_SELFTEST
/* KRETSA_SELFTEST=3: press buttons on a schedule, to test the controls. x > 0
 * puts the cursor there first. Expected end state in the comments. */
static void pad_script(void)
{
        static const struct { uint16_t from, to, buttons; int16_t x, y; } script[] = {
                { 60, 63, B_A, 0, 0 },                  /* play A from its nearest cue */
                { 150, 153, B_B, 0, 0 },                /* active deck: B */
                { 180, 183, B_C, 450, 127 },            /* click B's SYNC */
                { 240, 243, B_A, 0, 0 },                /* play B, on the beat */
                { 420, 423, B_C, 545, 284 },            /* click hot cue 4: jump, on the beat */
                { 600, 603, B_C, 340, 399 },            /* click track 4 (2 clicks load it) */
                { 640, 643, B_C, 340, 399 },            /* load it on B, keeps playing, synced */
                { 900, 903, B_C, 352, 305 },            /* grab the crossfader ... */
                { 903, 960, B_C | B_RIGHT, 0, 0 },      /* ... and drag it all the way right */
                { 1000, 1003, B_C, 335, 187 },          /* grab A's channel fader ... */
                { 1003, 1023, B_C | B_DOWN, 0, 0 },     /* ... and pull it down some way */
                { 1100, 1103, B_C, 570, 305 },          /* SPLIT: 'not yet' message */
                { 1160, 1163, B_C, 366, 168 },          /* kill B's LOW */
                { 1200, 1203, B_C, 297, 117 },          /* A's filter knob ... */
                { 1203, 1218, B_C | B_DOWN, 0, 0 },     /* ... down: low-pass */
                { 1260, 1263, B_C, 406, 82 },           /* B's GAIN ... */
                { 1263, 1275, B_C | B_UP, 0, 0 },       /* ... up */
                { 1320, 1323, B_C, 335, 82 },           /* A's HI: move it ... */
                { 1323, 1340, B_C | B_UP, 0, 0 },
                { 1360, 1363, B_C, 335, 82 }, { 1372, 1375, B_C, 335, 82 },  /* ... and double-click: centred */
                { 1440, 1443, B_C, 221, 267 },          /* A: loop 4 beats */
                { 1560, 1563, B_C, 90, 52 },            /* FX1 on (ECHO) */
                { 1620, 1623, B_C, 532, 34 }, { 1660, 1663, B_C, 532, 34 },   /* FX2: two further, FLANGE */
                { 1700, 1703, B_C, 510, 52 },           /* on */
                { 1740, 1743, B_C, 625, 38 },           /* its RATE ... */
                { 1743, 1758, B_C | B_UP, 0, 0 },       /* ... up */
                { 1860, 1863, B_C, 56, 34 },            /* FX1: one back, PAN */
                { 1920, 1923, B_B, 0, 0 },              /* active deck: A */
                { 1950, 1953, B_C, 30, 267 },           /* stop it */
                { 2010, 2013, B_C, 100, 190 },          /* grab its waveform ... */
                { 2013, 2043, B_C | B_RIGHT, 0, 0 },    /* ... back, out of the loop */
                { 2100, 2103, B_R, 0, 0 }, { 2110, 2113, B_R, 0, 0 },   /* 2 ms on */
                { 2160, 2163, B_C, 92, 284 },           /* hot cue 3: set there */
                { 2220, 2223, B_C, 170, 190 },          /* drag it on a little */
                { 2223, 2235, B_C | B_LEFT, 0, 0 },
                { 2280, 2283, B_C, 125, 284 },          /* set 4 ... */
                { 2340, 2346, B_X, 0, 0 }, { 2342, 2345, B_C, 125, 284 },       /* ... and remove it */
                { 2400, 2403, B_C, 92, 284 },           /* back to 3 */
                { 2460, 2463, B_C, 30, 267 },           /* play */
                { 2580, 2583, B_C, 221, 267 },          /* loop 4 beats ... */
                { 2640, 2643, B_C, 158, 284 },          /* ... stored on 5 */
                { 2760, 2763, B_C, 92, 284 },           /* to 3, playing */
        };
        uint16_t now = 0;
        for (uint32_t i = 0; i < sizeof(script) / sizeof(script[0]); i++) {
                if (vblanks >= script[i].from && vblanks < script[i].to) {
                        now |= script[i].buttons;
                        if (vblanks == script[i].from && script[i].x > 0) {
                                cursor_x = script[i].x;
                                cursor_y = script[i].y;
                        }
                }
        }
        static uint16_t before;
        pad.pressed.raw = now;
        pad.held.raw = now & (uint16_t)~before;
        before = now;
}
#endif

static void pad_sample(void)
{
        static int32_t speed, fx = 352 << 8, fy = 240 << 8;

        smpc_peripheral_process();
        smpc_peripheral_digital_port(1, &pad);
#ifdef KRETSA_SELFTEST
        pad_script();
        if (cursor_x != (fx >> 8) || cursor_y != (fy >> 8)) {
                fx = cursor_x << 8;
                fy = cursor_y << 8;
        }
#endif
        const uint16_t b = pad.pressed.raw;

        /* Starts at a pixel per VBlank for aiming, reaches 7 in half a second */
        if ((b & (B_LEFT | B_RIGHT | B_UP | B_DOWN)) == 0) {
                speed = 0x100;
        } else {
                if (b & B_LEFT) fx -= speed;
                if (b & B_RIGHT) fx += speed;
                if (b & B_UP) fy -= speed;
                if (b & B_DOWN) fy += speed;
                if (fx < 8 << 8) fx = 8 << 8;
                if (fx > 695 << 8) fx = 695 << 8;
                if (fy < 4 << 8) fy = 4 << 8;
                if (fy > 472 << 8) fy = 472 << 8;
                cursor_x = (int16_t)(fx >> 8);
                cursor_y = (int16_t)(fy >> 8);
                speed += 0x34;
                if (speed > 0x700) speed = 0x700;
        }
        if (pad.held.raw & B_C) {
                click_x = cursor_x;
                click_y = cursor_y;
        }
        pad_taps |= pad.held.raw;
}

static void stop_at_cue(uint8_t i)
{
        const uint32_t cue = nearest_cue(decks[i]);
        jump_cancel(i);
        deck_pause(decks[i]);
        jump(i, cue, false, 0);
}
static void click(const ui_control_t *c, uint16_t held)
{
        deck_t *d = decks[c->deck];

        if (loading(c->deck) && (c->action == UI_PLAY || c->action == UI_CUE || c->action == UI_CUE_PLAY ||
            c->action == UI_SYNC || c->action == UI_MASTER || c->action == UI_HOTCUE || c->action == UI_SEEK ||
            c->action == UI_LOOP_IN || c->action == UI_LOOP_OUT || c->action == UI_LOOP || c->action == UI_WAVE)) {
                return;                            /* about to change tracks anyway */
        }
        if (jumps[c->deck].on && (c->action == UI_LOOP_IN || c->action == UI_LOOP_OUT || c->action == UI_LOOP)) {
                return;                            /* not here any more, not there yet */
        }
        switch (c->action) {
        case UI_FOCUS:
                ui.focus = c->deck;
                break;
        case UI_PLAY:
                if (jumps[c->deck].on && !d->playing) {
                        jumps[c->deck].play ^= true;       /* it will start there */
                        break;
                }
                jump_cancel(c->deck);
                if (d->playing) deck_pause(d);
                else deck_start(d, deck_position(d), beat_ref(c->deck));
                break;
        case UI_CUE:
                stop_at_cue(c->deck);
                break;
        case UI_CUE_PLAY:
                jump(c->deck, nearest_cue(d), true, 0);
                break;
        case UI_SYNC:
                if (ui.synced[c->deck]) sync_off(); else sync_on(c->deck);
                break;
        case UI_MASTER:
                if (ui.synced[c->deck]) sync_on(c->deck ^ 1);      /* swap roles */
                else ui.master = c->deck;
                break;
        case UI_HOTCUE:
                if (held & B_X) cue_remove(c->deck, c->arg);
                else if (!hotcue(c->deck, c->arg)) cue_set(c->deck, c->arg);
                break;
        case UI_WAVE:
                if (d->playing) notify("Stop the deck to drag its waveform");
                break;
        case UI_LOOP_IN:
                loop_in(c->deck);
                break;
        case UI_LOOP_OUT:
                loop_out(c->deck);
                break;
        case UI_LOOP:
                loop_beats(c->deck, c->arg);
                break;
        case UI_SEEK: {
                int32_t px = click_x - (c->x + 1);
                if (px < 0) px = 0;
                uint32_t at = (uint32_t)((uint64_t)px * d->frames / (uint32_t)(c->w - 2));
                if (at >= d->frames) at = d->frames - 1;
                jump(c->deck, at, d->playing, 0);
                break;
        }
        case UI_TEMPO:
                if (ui.synced[c->deck]) notify("Sync is on: deck %c sets the tempo", c->deck ? 'A' : 'B');
                break;
        case UI_KILL:
                ui.kill[c->deck][c->arg] ^= true;
                knobs_set(c->deck);
                break;
        case UI_KNOB: {                            /* double click: back to the middle */
                static const ui_control_t *last;
                static uint32_t last_at;
                if (last == c && vblanks - last_at < 30) {
                        ui.knob[c->deck][c->arg] = 0;
                        knobs_set(c->deck);
                }
                last = c;
                last_at = vblanks;
                break;
        }
        case UI_FX_NAME:
                fx_show(c->deck, (uint8_t)((ui.fx_type[c->deck] + (c->arg ? 1 : fx_count() - 1)) % fx_count()));
                notify("FX%u: %s", c->deck + 1, fx_name(ui.fx_type[c->deck]));
                break;
        case UI_FX_ON:
                fx_onoff(c->deck, !ui.fx_on[c->deck]);
                break;
        case UI_FX_KNOB: {                         /* double click: where it started */
                static const ui_control_t *last_fx;
                static uint32_t last_fx_at;
                if (last_fx == c && vblanks - last_fx_at < 30) {
                        fx_turn(c->deck, c->arg, fx_knob_start(ui.fx_type[c->deck], c->arg));
                }
                last_fx = c;
                last_fx_at = vblanks;
                fx_notify(c->deck, c->arg);
                break;
        }
        case UI_ROW: {
                const uint32_t i = ui.top + c->arg;
                if (i >= ui.db->count) break;
                if (i == ui.sel) {
                        if (load_begin(ui.focus, track_at(ui.db, i))) {
                                notify("Loading %s on deck %c", track_at(ui.db, i)->title, ui.focus ? 'B' : 'A');
                        }
                } else {
                        ui.sel = i;
                        notify("Click again to load it on deck %c", ui.focus ? 'B' : 'A');
                }
                break;
        }
        case UI_LATER:
                notify("%s: not working yet", c->name);
                break;
        default:
                break;
        }
}

static int32_t limit(int32_t v, int32_t lo, int32_t hi)
{
        return v < lo ? lo : v > hi ? hi : v;
}

/* C is held down on a fader: it moves as far as the cursor has since. */
static void drag(const ui_control_t *c, int32_t from, int32_t dx, int32_t dy)
{
        deck_t *d = decks[c->deck];

        switch (c->action) {
        case UI_TEMPO:
                if (!ui.synced[c->deck]) {
                        /* 0.14 % per line; sticks at 0 on the way past */
                        int32_t p = limit(from + dy * DECK_PITCH_MAX / ((c->h - UI_CAP) / 2), -DECK_PITCH_MAX, DECK_PITCH_MAX);
                        if (p > -12 && p < 12) p = 0;
                        if (p != d->pitch_x100) deck_pitch_set(d, (int16_t)p);
                }
                break;
        case UI_WAVE:                              /* the music moves with the hand: 10 ms per pixel */
                if (from - dx * 441 != (int32_t)deck_position(d)) scrub(c->deck, from - dx * 441);
                break;
        case UI_VOLUME:
                ui.volume[c->deck] = (uint8_t)limit(from + dy * VOLUME_MAX / (c->h - UI_CAP), 0, VOLUME_MAX);
                levels_set();
                break;
        case UI_KNOB: {                            /* up is more; sticks in the middle */
                int32_t v = limit(from - dy, -64, 64);
                if (dy == 0) break;
                if (v > -4 && v < 4) v = 0;
                if (v != ui.knob[c->deck][c->arg]) {
                        ui.knob[c->deck][c->arg] = (int8_t)v;
                        knobs_set(c->deck);
                }
                break;
        }
        case UI_FX_KNOB: {
                const int8_t v = (int8_t)limit(from - dy, -64, 64);
                if (dy == 0 || v == ui.fx_knob[c->deck][c->arg]) break;
                fx_turn(c->deck, c->arg, v);
                fx_notify(c->deck, c->arg);
                break;
        }
        case UI_XFADE:
                xfade_set((uint8_t)limit(from + dx / 2, 0, XFADE_MAX));
                break;
        case UI_SCROLL:
                if (ui.db->count > UI_LIST_ROWS) {
                        ui.top = (uint32_t)limit(from + dy * (int32_t)ui.db->count / (UI_LIST_ROWS * 14), 0,
                            (int32_t)(ui.db->count - UI_LIST_ROWS));
                }
                break;
        default:
                break;
        }
}

static void controls(void)
{
        static const ui_control_t *grabbed;
        static int32_t grab_from, grab_x, grab_y;

        const uint8_t mask = cpu_intc_mask_get();
        cpu_intc_mask_set(15);
        const uint16_t taps = pad_taps, down = pad.pressed.raw;
        const int32_t x = cursor_x, y = cursor_y, cx = click_x, cy = click_y;
        pad_taps = 0;
        cpu_intc_mask_set(mask);

        if (taps & B_B) ui.focus ^= 1;
        deck_t *d = decks[ui.focus];
        if ((taps & B_A) && !loading(ui.focus)) {
                if (d->playing) stop_at_cue(ui.focus);
                else jump(ui.focus, nearest_cue(d), true, 0);
        }

        if (taps & B_C) {
                grabbed = ui_hit(cx, cy);
                if (grabbed != NULL) {
                        grab_x = cx;
                        grab_y = cy;
                        grab_from = grabbed->action == UI_TEMPO ? decks[grabbed->deck]->pitch_x100
                            : grabbed->action == UI_VOLUME ? ui.volume[grabbed->deck]
                            : grabbed->action == UI_WAVE ? (int32_t)deck_position(decks[grabbed->deck])
                            : grabbed->action == UI_SCROLL ? (int32_t)ui.top : xfade;
                        click(grabbed, down);
                        if (grabbed->action == UI_KNOB) grab_from = ui.knob[grabbed->deck][grabbed->arg];
                        if (grabbed->action == UI_FX_KNOB) grab_from = ui.fx_knob[grabbed->deck][grabbed->arg];
                }
        }
        if (!(down & B_C)) {
                if (grabbed != NULL && grabbed->action == UI_WAVE) scrub_end(grabbed->deck);
                grabbed = NULL;
        }
        else if (grabbed != NULL) drag(grabbed, grab_from, x - grab_x, y - grab_y);

        /* A stopped deck: a millisecond per press, more when held */
        static uint32_t fine_since;
        static int8_t fine_deck = -1;
        if (taps & (B_L | B_R)) fine_since = vblanks;
        if ((down | taps) & (B_L | B_R) && grabbed == NULL && stopped(ui.focus)) {
                if (taps & (B_L | B_R) || vblanks - fine_since > 24) {
                        if (fine_deck >= 0 && fine_deck != ui.focus) scrub_end((uint8_t)fine_deck);
                        fine_deck = (int8_t)ui.focus;
                        scrub(ui.focus, (int32_t)deck_position(d) + (((down | taps) & B_R) ? 44 : -44));
                }
        } else if (fine_deck >= 0) {
                scrub_end((uint8_t)fine_deck);
                fine_deck = -1;
        }

        sync_update();
        /* Platter nudge: only for decks mixed by hand */
        for (uint8_t i = 0; i < 2; i++) {
                if (ui.synced[i]) continue;
                int16_t bend = 0;
                if (i == ui.focus && !ui.synced[i ^ 1] && decks[i]->playing) {
                        bend = (down & B_R) ? NUDGE_X100 : (down & B_L) ? -NUDGE_X100 : 0;
                }
                if (bend != decks[i]->bend_x100) deck_bend_set(decks[i], bend);
        }

        ui.cursor_x = (int16_t)x;
        ui.cursor_y = (int16_t)y;
        ui.hover = grabbed != NULL ? grabbed : ui_hit(x, y);
        ui.pressed = grabbed != NULL;
}
#endif
static uint32_t longest_pass;              /* slowest trip round the main loop, in VBlanks */

static void status_line(void)
{
        char s[128];
        uint32_t secs = 0;

        for (uint32_t i = 0; i < ui.db->count; i++) {
                secs += track_at(ui.db, i)->frames / track_at(ui.db, i)->sample_rate;
        }
#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST == 7
        snprintf(s, sizeof(s), "longest freeze %lu \x7f underruns %lu / %lu \x7f cd errors %lu \x7f buffers %lu / %lu s", longest_pass,
            deck_a.stats.underruns, deck_b.stats.underruns, deck_cd_stats.errors,
            deck_buffered_x10(&deck_a) / 10, deck_buffered_x10(&deck_b) / 10);
        ui_notice(s);
        return;
#endif
#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST == 4
        snprintf(s, sizeof(s), "ready after (frames): audio %lu cover %lu waveform %lu \x7f longest freeze %lu \x7f buffers %lu / %lu s \x7f underruns %lu",
            loads[1].audio_v, loads[1].cover_v, loads[1].wfm_v, longest_pass, deck_buffered_x10(&deck_a) / 10,
            deck_buffered_x10(&deck_b) / 10, deck_a.stats.underruns + deck_b.stats.underruns);
        ui_notice(s);
        return;
#endif
        snprintf(s, sizeof(s), "%u tracks \x7f %lu:%02lu \x7f on disc \x7f deck buffers %lu s / %lu s \x7f underruns %lu \x7f cd errors %lu",
            ui.db->count, secs / 60, secs % 60, deck_buffered_x10(&deck_a) / 10, deck_buffered_x10(&deck_b) / 10,
            deck_a.stats.underruns + deck_b.stats.underruns,
            deck_cd_stats.errors + deck_a.stats.cd_errors + deck_b.stats.cd_errors);
        ui_notice(s);
}

int main(void)
{
        cdfs_filelist_entry_t *entries = cdfs_entries_alloc(-1);
        cdfs_config_default_set();
        cdfs_filelist_init(&filelist, entries, -1);
        cdfs_filelist_root_read(&filelist);

#ifdef KRETSA_BENCH
        dbgio_init();
        dbgio_dev_default_init(DBGIO_DEV_VDP2_ASYNC);
        dbgio_dev_font_load();
        dram_cart_init();
        load_library();
        const cdfs_filelist_entry_t *bf = find_entry("T000.ADP");
        bench_run(bf != NULL ? bf->starting_fad : 150);
#endif

        if (!read_file("UI.BIN", UI_BIN_BUFFER, THUMB_BYTES) || !ui_init(UI_BIN_BUFFER)) {
                vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 20, 2, 2));
                for (;;) show();
        }
        ui_notice("Reading the library...");
        show();

        dram_cart_init();
        ui.cart_ok = dram_cart_id_get() == DRAM_CART_ID_4MIB;
        if (!ui.cart_ok) stop("No 4 MB RAM cart found. Kretsa needs one for its deck buffers.");
        ui.db = load_library();
        if (ui.db == NULL) stop("No track library on this disc. Make one with tools/trackconv.py.");
#ifndef SCRIPTED
        cues_init((trackdb_header_t *)(uintptr_t)ui.db);
#endif
        const cdfs_filelist_entry_t *th = find_entry("THUMBS.BIN");
        if (th != NULL && th->size == ui.db->count * UI_THUMB_BYTES &&
            read_file("THUMBS.BIN", THUMB_BUFFER, THUMB_BYTES)) ui.thumbs = THUMB_BUFFER;

        /* 4 SCSP slots, 144 KB of sound RAM and 2 MB of cart each */
        uint8_t *cart = (uint8_t *)dram_cart_area_get();
        deck_init(&deck_a, 0, 0, cart);
        deck_init(&deck_b, 4, 4 * DECK_RING_STRIDE, cart + DECK_CART_BYTES);
        for (uint8_t i = 0; i < 2 && i < ui.db->count; i++) {
                if (load_begin(i, track_at(ui.db, i))) {
                        while (loading(i)) load_update();
                }
        }
        xfade_set(XFADE_MAX / 2);
        fx_setup();

#if defined(KRETSA_SELFTEST) && KRETSA_SELFTEST == 2
        deck_seek(&deck_b, 44100 * 60);
        xfade_set(0);
        deck_play(&deck_a);
        deck_play(&deck_b);
#elif defined(SCRIPTED)
        if (KRETSA_SELFTEST >= 5) {
                deck_seek(&deck_a, 44100 * 60);
                xfade_set(0);
        }
        if (KRETSA_SELFTEST == 9) {
                load_begin(1, track_at(ui.db, 0));
                while (loading(1)) load_update();
                deck_seek(&deck_b, 44100 * 60);
                xfade_set(XFADE_MAX);
                deck_play(&deck_b);
        } else {
                deck_play(&deck_a);
        }
        if (KRETSA_SELFTEST == 4) {
                xfade_set(0);
                sync_on(1);
                deck_start(&deck_b, 0, &deck_a);
        }
#endif
        vblanks = 0;
#ifndef SCRIPTED
        pad_taps = 0;                      /* ignore presses made while loading */
#endif

        /* One pass per frame. The decks don't depend on it keeping up. */
        uint32_t idle = 0, since = 0, irq = 0, status_at = 0, pass_at = vblanks;
        for (;;) {
                if (vblanks - pass_at > longest_pass && pass_at > 120) longest_pass = vblanks - pass_at;
                pass_at = vblanks;
                load_update();
#ifdef SCRIPTED
                selftest();
                sync_update();
#else
                controls();
                cues_update();
#endif
                for (uint32_t i = 0; i < 2; i++) {    /* ran off the end */
                        if (decks[i]->playing && deck_position(decks[i]) >= decks[i]->frames) deck_pause(decks[i]);
                }
                ui.xfade = xfade;
                ui_update(&ui);
                if (vblanks - status_at >= 60) {
                        status_at = vblanks;
                        if ((int32_t)(vblanks - notice_until) >= 0) status_line();
                }
                const uint16_t t0 = cpu_frt_count_get();
                for (const uint32_t v = vblanks; vblanks == v; ) { }
                idle += (uint16_t)(cpu_frt_count_get() - t0);

                if (vblanks - since >= 30) {       /* share of the last half second in use */
                        const uint32_t ticks = (vblanks - since) * 3737;   /* 223.7 kHz / 59.94 */
                        const uint32_t irq_now = deck_cd_stats.irq_audio + deck_cd_stats.irq_cd;
                        const uint32_t busy = (ticks > idle ? ticks - idle : 0) + irq_now - irq;
                        ui.cpu_pct = (uint8_t)(busy >= ticks ? 100 : busy * 100 / ticks);
                        irq = irq_now;
                        idle = 0;
                        since = vblanks;
                }
        }
}

static void vblank_in(void *work __unused)
{
        ui_vblank();
        vblanks++;
#ifndef SCRIPTED
        pad_sample();
#endif
        if (deck_b.cart != NULL) {
                decks_service(decks, 2);
        }
}

static void vblank_out(void *work __unused)
{
        smpc_peripheral_intback_issue();
}

void user_init(void)
{
#ifdef KRETSA_BENCH
        vdp2_tvmd_display_res_set(VDP2_TVMD_INTERLACE_NONE, VDP2_TVMD_HORZ_NORMAL_A, VDP2_TVMD_VERT_224);
        vdp2_scrn_back_color_set(VDP2_VRAM_ADDR(3, 0x01FFFE), RGB1555(1, 4, 4, 5));
        vdp2_tvmd_display_set();
#else
        ui_video_init();
#endif
        cpu_frt_init(CPU_FRT_CLOCK_DIV_128);
        cd_block_init();
        smpc_peripheral_init();
        deck_audio_init();             /* before the INTBACK handler goes in */

        vdp_sync_vblank_in_set(vblank_in, NULL);
        vdp_sync_vblank_out_set(vblank_out, NULL);
        irq_guard_init();              /* after everything that installs a handler */
}