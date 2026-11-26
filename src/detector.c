#include "detector.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void window_init(window_t *w, unsigned threshold) {
    memset(w, 0, sizeof(*w));
    if (threshold > 0) {
        w->cap = threshold;
        w->times = safe_malloc(threshold * sizeof(*w->times));
    }
}

/* Add an event; true if `cap` events happened within `span` seconds. */
static bool window_add(window_t *w, time_t now, unsigned span) {
    if (w->cap == 0) return false;
    w->times[w->next] = now;
    w->next = (w->next + 1) % w->cap;
    if (w->filled < w->cap) w->filled++;
    if (w->filled < w->cap) return false;
    /* Buffer is full: w->next now points at the oldest of the last `cap` events. */
    return now - w->times[w->next] < (time_t)span;
}

void detector_init(detector_t *d, bool enabled, unsigned window_sec,
                   unsigned mass_changes, unsigned encrypted_files) {
    memset(d, 0, sizeof(*d));
    d->enabled = enabled && window_sec > 0;
    d->window_sec = window_sec;
    window_init(&d->changes, d->enabled ? mass_changes : 0);
    window_init(&d->encrypted, d->enabled ? encrypted_files : 0);
}

void detector_destroy(detector_t *d) {
    free(d->changes.times);
    free(d->encrypted.times);
    memset(d, 0, sizeof(*d));
}

bool detector_looks_encrypted(double prev_entropy, double new_entropy, long long size) {
    return size >= ENTROPY_MIN_SIZE && prev_entropy >= 0.0 &&
           prev_entropy < ENTROPY_NORMAL_MAX && new_entropy >= ENTROPY_ENCRYPTED;
}

static bool fire(detector_t *d, time_t now) {
    if (d->last_alert != 0 && now - d->last_alert < (time_t)d->window_sec) return false;
    d->last_alert = now;
    return true;
}

bool detector_record_change(detector_t *d, time_t now, char *reason, size_t len) {
    if (!d->enabled || !window_add(&d->changes, now, d->window_sec) || !fire(d, now)) return false;
    snprintf(reason, len, "%u files changed, renamed or deleted within %u seconds",
             d->changes.cap, d->window_sec);
    return true;
}

bool detector_record_encrypted(detector_t *d, time_t now, char *reason, size_t len) {
    if (!d->enabled || !window_add(&d->encrypted, now, d->window_sec) || !fire(d, now)) return false;
    snprintf(reason, len, "%u files were rewritten with encrypted-looking content within %u seconds",
             d->encrypted.cap, d->window_sec);
    return true;
}
