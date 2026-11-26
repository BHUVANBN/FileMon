#ifndef DETECTOR_H
#define DETECTOR_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/*
 * Suspicious-activity detector.
 *
 * Ransomware and runaway scripts look different from normal work: many files
 * are rewritten, renamed or deleted in a short time, and rewritten files often
 * turn from ordinary content (text, documents) into random-looking bytes,
 * which is what encryption produces.
 *
 * The detector counts two things inside a sliding time window:
 *   - changes:   modifications, deletions and renames
 *   - encrypted: files whose content went from low to very high entropy
 * and raises an alert when either count reaches its threshold.
 */

/* Content with at least this many bits of entropy per byte looks encrypted
 * (random data is 8.0; text is usually 4-5; already-compressed formats like
 * JPEG/ZIP are also high, which is why we require the *previous* version
 * to have been low). */
#define ENTROPY_ENCRYPTED 7.2
#define ENTROPY_NORMAL_MAX 6.0
#define ENTROPY_MIN_SIZE 1024

typedef struct {
    time_t *times;
    unsigned cap;     /* = threshold */
    unsigned next;
    unsigned filled;
} window_t;

typedef struct {
    bool enabled;
    unsigned window_sec;
    window_t changes;
    window_t encrypted;
    time_t last_alert;
} detector_t;

void detector_init(detector_t *d, bool enabled, unsigned window_sec,
                   unsigned mass_changes, unsigned encrypted_files);
void detector_destroy(detector_t *d);

/* True if a rewrite from prev_entropy to new_entropy looks like encryption. */
bool detector_looks_encrypted(double prev_entropy, double new_entropy, long long size);

/* Record an event. Returns true (and fills reason) when an alert should fire.
 * Alerts are rate-limited to one per window. */
bool detector_record_change(detector_t *d, time_t now, char *reason, size_t reason_len);
bool detector_record_encrypted(detector_t *d, time_t now, char *reason, size_t reason_len);

#endif /* DETECTOR_H */
