#ifndef CLIP_H
#define CLIP_H
#include <stddef.h>

/* internal register only */
void clip_set_reg(const char *s, size_t n);
/* internal register + system clipboard. returns a short note on how it was sent. */
const char *clip_set_sys(const char *s, size_t n);
/* system clipboard if something else changed it since we last wrote, else the register */
const char *clip_get(size_t *n);

#endif
