/* SPDX-License-Identifier: GPL-3.0-only */
/* Tytuł, wykonawca i album z plików MP3, FLAC, Ogg/Opus i MP4. */
#ifndef TAGS_H
#define TAGS_H

typedef struct { char title[200], artist[160], album[160]; } Tags;

void read_tags(const char *path, Tags *t);     /* brak znacznika = pusty napis */

#endif
