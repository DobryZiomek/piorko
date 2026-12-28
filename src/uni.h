/* SPDX-License-Identifier: GPL-3.0-only */
/* Unicode i base64: wspólne dla terminala i programów pk-*. */
#ifndef UNI_H
#define UNI_H

#include <stddef.h>
#include <stdint.h>

int      cp_width(uint32_t cp);                    /* 0, 1 albo 2 kolumny */
uint32_t cp_compose(uint32_t base, uint32_t mark); /* 0 = nie ma takiej litery */
uint32_t cp_fold(uint32_t cp);                     /* mała litera bez ogonków */
int      utf8_put(uint32_t cp, uint8_t *out);      /* zwraca liczbę bajtów */
/* Czyta znak z [s, e); błędny bajt daje U+FFFD i zużywa jeden bajt. */
uint32_t utf8_next(const uint8_t **s, const uint8_t *e);
size_t   b64_decode(const uint8_t *s, size_t n, uint8_t *out);
size_t   b64_encode(const uint8_t *s, size_t n, char *out);

#endif
