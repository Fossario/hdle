#ifndef UTIL_H
#define UTIL_H
#include <stddef.h>

/* growable string, always NUL terminated */
typedef struct { char *p; size_t len, cap; } Str;

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrndup(const char *s, size_t n);

void str_init(Str *s);
void str_free(Str *s);
void str_add(Str *s, const char *d, size_t n);
void str_adds(Str *s, const char *d);
void str_addc(Str *s, char c);
void str_addf(Str *s, const char *fmt, ...);
void str_insert(Str *s, size_t at, const char *d, size_t n);
void str_erase(Str *s, size_t at, size_t n);
void str_truncate(Str *s, size_t n);

#endif
