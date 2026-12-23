#define _DEFAULT_SOURCE
#include "buf.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void lines_grow(Buf *b, int need)
{
	int c = b->cap ? b->cap : 64;
	if (need <= b->cap) return;
	while (c < need) c *= 2;
	b->lines = xrealloc(b->lines, (size_t)c * sizeof(Str));
	b->cap = c;
}

void buf_init(Buf *b)
{
	memset(b, 0, sizeof *b);
	lines_grow(b, 1);
	str_init(&b->lines[0]);
	b->nlines = 1;
	b->final_nl = 1;
	b->next_rev = 1;
}

/* ---- groups / history ---- */

static void group_free(Group *g)
{
	for (size_t i = 0; i < g->n; i++) str_free(&g->e[i].text);
	free(g->e);
	memset(g, 0, sizeof *g);
}

static void stack_push(Group **v, size_t *n, size_t *cap, Group g)
{
	if (*n == *cap) {
		*cap = *cap ? *cap * 2 : 32;
		*v = xrealloc(*v, *cap * sizeof **v);
	}
	(*v)[(*n)++] = g;
}

void buf_begin(Buf *b, Pos c)
{
	if (b->open) return;
	memset(&b->cur, 0, sizeof b->cur);
	b->cur.before = c;
	b->open = 1;
}

void buf_end(Buf *b, Pos c)
{
	if (!b->open) return;
	if (b->cur.n) {
		b->cur.after = c;
		b->cur.rev = b->next_rev++;
		stack_push(&b->undo, &b->nundo, &b->capundo, b->cur);
	} else {
		group_free(&b->cur);
	}
	memset(&b->cur, 0, sizeof b->cur);
	b->open = 0;
}

static unsigned long top_rev(const Buf *b)
{
	return b->nundo ? b->undo[b->nundo - 1].rev : 0;
}

int buf_dirty(const Buf *b)
{
	return (b->open && b->cur.n) || top_rev(b) != b->saved_rev;
}

Pos buf_end_of(Pos p, const char *s, size_t n)
{
	size_t nl = 0, last = 0;
	for (size_t i = 0; i < n; i++)
		if (s[i] == '\n') { nl++; last = i; }
	if (!nl) return (Pos){p.y, p.x + (int)n};
	return (Pos){p.y + (int)nl, (int)(n - last - 1)};
}

/* ---- raw ops, no history ---- */

static void raw_insert(Buf *b, Pos p, const char *s, size_t n)
{
	int k = 0;
	for (size_t i = 0; i < n; i++) if (s[i] == '\n') k++;
	if (!k) { str_insert(&b->lines[p.y], (size_t)p.x, s, n); return; }

	Str tail;
	str_init(&tail);
	str_add(&tail, b->lines[p.y].p + p.x, b->lines[p.y].len - (size_t)p.x);
	str_truncate(&b->lines[p.y], (size_t)p.x);

	lines_grow(b, b->nlines + k);
	memmove(&b->lines[p.y + 1 + k], &b->lines[p.y + 1],
	        (size_t)(b->nlines - p.y - 1) * sizeof(Str));
	b->nlines += k;

	int y = p.y;
	size_t st = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i == n || s[i] == '\n') {
			if (y > p.y) str_init(&b->lines[y]);
			str_add(&b->lines[y], s + st, i - st);
			y++;
			st = i + 1;
		}
	}
	str_add(&b->lines[y - 1], tail.p, tail.len);
	str_free(&tail);
}

static void raw_erase(Buf *b, Pos a, Pos e)
{
	if (a.y == e.y) { str_erase(&b->lines[a.y], (size_t)a.x, (size_t)(e.x - a.x)); return; }
	Str *la = &b->lines[a.y];
	str_truncate(la, (size_t)a.x);
	str_add(la, b->lines[e.y].p + e.x, b->lines[e.y].len - (size_t)e.x);
	for (int y = a.y + 1; y <= e.y; y++) str_free(&b->lines[y]);
	memmove(&b->lines[a.y + 1], &b->lines[e.y + 1],
	        (size_t)(b->nlines - e.y - 1) * sizeof(Str));
	b->nlines -= e.y - a.y;
}

void buf_text(const Buf *b, Pos a, Pos e, Str *out)
{
	if (a.y == e.y) { str_add(out, b->lines[a.y].p + a.x, (size_t)(e.x - a.x)); return; }
	str_add(out, b->lines[a.y].p + a.x, b->lines[a.y].len - (size_t)a.x);
	str_addc(out, '\n');
	for (int y = a.y + 1; y < e.y; y++) {
		str_add(out, b->lines[y].p, b->lines[y].len);
		str_addc(out, '\n');
	}
	str_add(out, b->lines[e.y].p, (size_t)e.x);
}

/* takes ownership of text */
static void record(Buf *b, int ins, Pos at, Str text)
{
	for (size_t i = 0; i < b->nredo; i++) group_free(&b->redo[i]);
	b->nredo = 0;

	if (!b->open) { memset(&b->cur, 0, sizeof b->cur); b->open = 1; }

	/* merge runs of typing so one undo doesn't eat a single character */
	if (ins && b->cur.n) {
		Edit *l = &b->cur.e[b->cur.n - 1];
		if (l->ins && pos_eq(buf_end_of(l->at, l->text.p, l->text.len), at)) {
			str_add(&l->text, text.p, text.len);
			str_free(&text);
			return;
		}
	}
	if (b->cur.n == b->cur.cap) {
		b->cur.cap = b->cur.cap ? b->cur.cap * 2 : 8;
		b->cur.e = xrealloc(b->cur.e, b->cur.cap * sizeof(Edit));
	}
	b->cur.e[b->cur.n++] = (Edit){ins, at, text};
}

Pos buf_insert(Buf *b, Pos p, const char *s, size_t n)
{
	if (!n) return p;
	raw_insert(b, p, s, n);
	Str t;
	str_init(&t);
	str_add(&t, s, n);
	record(b, 1, p, t);
	return buf_end_of(p, s, n);
}

void buf_erase(Buf *b, Pos a, Pos e, Str *out)
{
	if (pos_lt(e, a)) { Pos t = a; a = e; e = t; }
	if (pos_eq(a, e)) return;
	Str t;
	str_init(&t);
	buf_text(b, a, e, &t);
	raw_erase(b, a, e);
	if (out) str_add(out, t.p, t.len);
	record(b, 0, a, t);
}

static void apply(Buf *b, const Edit *e, int inverse)
{
	if (e->ins != inverse) raw_insert(b, e->at, e->text.p, e->text.len);
	else raw_erase(b, e->at, buf_end_of(e->at, e->text.p, e->text.len));
}

int buf_undo(Buf *b, Pos *c)
{
	if (!b->nundo) return 0;
	Group g = b->undo[--b->nundo];
	for (size_t i = g.n; i-- > 0;) apply(b, &g.e[i], 1);
	*c = g.before;
	stack_push(&b->redo, &b->nredo, &b->capredo, g);
	return 1;
}

int buf_redo(Buf *b, Pos *c)
{
	if (!b->nredo) return 0;
	Group g = b->redo[--b->nredo];
	for (size_t i = 0; i < g.n; i++) apply(b, &g.e[i], 0);
	*c = g.after;
	stack_push(&b->undo, &b->nundo, &b->capundo, g);
	return 1;
}

/* ---- files ---- */

int buf_load(Buf *b, const char *path, char *err, size_t errlen)
{
	free(b->path);
	b->path = xstrndup(path, strlen(path));
	FILE *f = fopen(path, "rb");
	if (!f) {
		if (errno == ENOENT) return 1;      /* new file */
		snprintf(err, errlen, "%s", strerror(errno));
		return 0;
	}
	Str d;
	str_init(&d);
	char tmp[65536];
	size_t n;
	while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) str_add(&d, tmp, n);
	int bad = ferror(f);
	fclose(f);
	if (bad) { snprintf(err, errlen, "read error"); str_free(&d); return 0; }

	char *nl = memchr(d.p, '\n', d.len);
	b->crlf = nl && nl > d.p && nl[-1] == '\r';

	for (int i = 0; i < b->nlines; i++) str_free(&b->lines[i]);
	b->nlines = 0;
	size_t s = 0;
	while (s < d.len) {
		char *e = memchr(d.p + s, '\n', d.len - s);
		size_t end = e ? (size_t)(e - d.p) : d.len;
		size_t ln = end - s;
		if (b->crlf && ln && d.p[s + ln - 1] == '\r') ln--;
		lines_grow(b, b->nlines + 1);
		str_init(&b->lines[b->nlines]);
		str_add(&b->lines[b->nlines], d.p + s, ln);
		b->nlines++;
		s = end + 1;
	}
	if (!b->nlines) { lines_grow(b, 1); str_init(&b->lines[0]); b->nlines = 1; }
	b->final_nl = !d.len || d.p[d.len - 1] == '\n';
	str_free(&d);
	return 1;
}

static int write_all(int fd, const char *s, size_t n)
{
	while (n) {
		ssize_t w = write(fd, s, n);
		if (w < 0) { if (errno == EINTR) continue; return 0; }
		s += w; n -= (size_t)w;
	}
	return 1;
}

int buf_save(Buf *b, const char *path, char *err, size_t errlen)
{
	Str o;
	str_init(&o);
	if (!(b->nlines == 1 && b->lines[0].len == 0)) {
		for (int i = 0; i < b->nlines; i++) {
			str_add(&o, b->lines[i].p, b->lines[i].len);
			if (i + 1 < b->nlines || b->final_nl) str_adds(&o, b->crlf ? "\r\n" : "\n");
		}
	}

	/* write next to the target and rename, so a crash can't leave half a file */
	char *real = realpath(path, NULL);
	const char *target = real ? real : path;
	struct stat st;
	int had = stat(target, &st) == 0;
	char tmp[4096];
	snprintf(tmp, sizeof tmp, "%s.hdle.%d", target, (int)getpid());

	int ok = 0;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, had ? (st.st_mode & 07777) : 0644);
	if (fd >= 0) {
		ok = write_all(fd, o.p, o.len) && fsync(fd) == 0;
		if (had) {
			if (fchmod(fd, st.st_mode & 07777)) {}
			if (fchown(fd, st.st_uid, st.st_gid)) {}  /* fails for non-root on foreign files, fine */
		}
		if (close(fd)) ok = 0;
		if (ok) ok = rename(tmp, target) == 0;
		if (!ok) { snprintf(err, errlen, "%s", strerror(errno)); unlink(tmp); }
	}
	if (!ok) {
		/* can't create files in that dir (or no rename), write in place */
		int fd2 = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd2 < 0) { snprintf(err, errlen, "%s", strerror(errno)); goto out; }
		ok = write_all(fd2, o.p, o.len);
		if (close(fd2)) ok = 0;
		if (!ok) snprintf(err, errlen, "%s", strerror(errno));
	}
out:
	if (ok) b->saved_rev = top_rev(b);
	free(real);
	str_free(&o);
	return ok;
}
