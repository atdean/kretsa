/*
 * The hot cues the user has changed, kept in the Saturn's backup memory: the
 * disc can't be written.
 */
#ifndef KRETSA_CUES_H
#define KRETSA_CUES_H

#include <stdbool.h>
#include <stdint.h>

#include "trackdb.h"

enum cues_result { CUES_OK, CUES_FULL, CUES_NO_MEMORY };

/* Read what is stored and put it in the library's records (in work RAM). */
void cues_init(trackdb_header_t *db);
/* This track's hot cues have changed. CUES_FULL: no room to keep them. */
enum cues_result cues_changed(const trackdb_record_t *t);
/* Write to backup memory if anything has changed since. */
enum cues_result cues_save(void);

#endif
