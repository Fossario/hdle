#ifndef BUF_H
#define BUF_H
#include <stddef.h>
#include "util.h"

/* x is a byte offset into the line, not a column */
typedef struct { int y, x; } Pos;

static inline int pos_lt(Pos a, Pos b) { return a.y < b.y || (a.y == b.y && a.x < b.x); }
static inline int pos_eq(Pos a, Pos b) { return a.y == b.y && a.x == b.x; }

/* every change is an insert or an erase of some text, undo just runs the opposite */
typedef struct { int ins; Pos at; Str text; } Edit;
typedef struct { Edit *e; size_t n, cap; Pos before, after; unsigned long rev; } Group;

typedef struct {
	Str *lines;
	int nlines, cap;
	char *path;
	int crlf, final_nl;

	Group *undo, *redo;
	size_t nundo, capundo, nredo, capredo;
	Group cur;
	int open;
	unsigned long next_rev, saved_rev;
} Buf;

void buf_init(Buf *b);
int  buf_load(Buf *b, const char *path, char *err, size_t errlen);
int  buf_save(Buf *b, const char *path, char *err, size_t errlen);

void buf_begin(Buf *b, Pos cursor);
void buf_end(Buf *b, Pos cursor);
int  buf_undo(Buf *b, Pos *cursor);
int  buf_redo(Buf *b, Pos *cursor);
int  buf_dirty(const Buf *b);

Pos  buf_insert(Buf *b, Pos p, const char *s, size_t n);
void buf_erase(Buf *b, Pos a, Pos e, Str *out);
void buf_text(const Buf *b, Pos a, Pos e, Str *out);
Pos  buf_end_of(Pos p, const char *s, size_t n);

#endif
