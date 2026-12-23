#include "util.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p) { fputs("hdle: out of memory\n", stderr); exit(1); }
	return p;
}

void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p) { fputs("hdle: out of memory\n", stderr); exit(1); }
	return p;
}

char *xstrndup(const char *s, size_t n)
{
	char *r = xmalloc(n + 1);
	memcpy(r, s, n);
	r[n] = 0;
	return r;
}

void str_init(Str *s)
{
	s->cap = 16;
	s->len = 0;
	s->p = xmalloc(s->cap);
	s->p[0] = 0;
}

void str_free(Str *s)
{
	free(s->p);
	s->p = NULL;
	s->len = s->cap = 0;
}

static void grow(Str *s, size_t need)
{
	size_t c = s->cap;
	if (need + 1 <= c) return;
	while (c < need + 1) c *= 2;
	s->p = xrealloc(s->p, c);
	s->cap = c;
}

void str_add(Str *s, const char *d, size_t n)
{
	grow(s, s->len + n);
	memcpy(s->p + s->len, d, n);
	s->len += n;
	s->p[s->len] = 0;
}

void str_adds(Str *s, const char *d) { str_add(s, d, strlen(d)); }
void str_addc(Str *s, char c) { str_add(s, &c, 1); }

void str_addf(Str *s, const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n > 0) str_add(s, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

void str_insert(Str *s, size_t at, const char *d, size_t n)
{
	grow(s, s->len + n);
	memmove(s->p + at + n, s->p + at, s->len - at);
	memcpy(s->p + at, d, n);
	s->len += n;
	s->p[s->len] = 0;
}

void str_erase(Str *s, size_t at, size_t n)
{
	memmove(s->p + at, s->p + at + n, s->len - at - n);
	s->len -= n;
	s->p[s->len] = 0;
}

void str_truncate(Str *s, size_t n)
{
	s->len = n;
	s->p[n] = 0;
}
