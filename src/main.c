/* hdle: small modal terminal editor. see README for keys. */
#define _DEFAULT_SOURCE
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "util.h"
#include "term.h"
#include "buf.h"
#include "clip.h"

enum { NORMAL, INSERT, VISUAL, VLINE };
#define K_GG 0x300001          /* "gg" after we've seen both keys */

typedef unsigned char uc;

static struct {
	Buf buf;
	Pos cur, vstart;
	int want;                  /* column we'd like to be in when moving vertically */
	int top, left;
	int mode;
	Str last_search;
	int search_fwd;
	int count, opcount;
	char op;
	int gp, rp;                /* saw 'g', saw 'r' */
	int quit, force_sys;
	int prompting;
	Str pl, pt;
} E;

static char msg[512];

#define LN(y) (&E.buf.lines[(y)])
#define NL    (E.buf.nlines)

static void setmsg(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
}

/* ---- utf-8 / columns. every code point is one cell, tabs expand, no wide chars ---- */

static int nx(const Str *s, int x)
{
	int n = (int)s->len;
	if (x >= n) return n;
	x++;
	while (x < n && (uc)(s->p[x] & 0xC0) == 0x80) x++;
	return x;
}

static int pv(const Str *s, int x)
{
	if (x <= 0) return 0;
	x--;
	while (x > 0 && (uc)(s->p[x] & 0xC0) == 0x80) x--;
	return x;
}

static int lastx(const Str *s) { return s->len ? pv(s, (int)s->len) : 0; }

static int dcol(const Str *s, int x)
{
	int c = 0;
	for (int i = 0; i < x && i < (int)s->len; i++) {
		if (s->p[i] == '\t') c += TAB_WIDTH - c % TAB_WIDTH;
		else if (((uc)s->p[i] & 0xC0) != 0x80) c++;
	}
	return c;
}

static int xfromcol(const Str *s, int want)
{
	int c = 0, i = 0, n = (int)s->len;
	while (i < n) {
		int w = s->p[i] == '\t' ? TAB_WIDTH - c % TAB_WIDTH : 1;
		if (c + w > want) break;
		c += w;
		i = nx(s, i);
	}
	return i;
}

static int fnb(const Str *s)
{
	int i = 0;
	while (i < (int)s->len && (s->p[i] == ' ' || s->p[i] == '\t')) i++;
	return i;
}

static int cls(uc c)
{
	if (c == ' ' || c == '\t' || c == '\n') return 0;
	if (isalnum(c) || c == '_' || c >= 0x80) return 1;
	return 2;
}

static int enc(int cp, char *o)
{
	if (cp < 0x80) { o[0] = (char)cp; return 1; }
	if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 63)); return 2; }
	if (cp < 0x10000) {
		o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63));
		return 3;
	}
	o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 63));
	o[2] = (char)(0x80 | ((cp >> 6) & 63)); o[3] = (char)(0x80 | (cp & 63));
	return 4;
}

static Pos insert_s(Pos p, const char *s) { return buf_insert(&E.buf, p, s, strlen(s)); }

/* ---- cursor ---- */

static void place(Pos t, int vert)
{
	if (t.y < 0) t.y = 0;
	if (t.y >= NL) t.y = NL - 1;
	int mx = E.mode == INSERT ? (int)LN(t.y)->len : lastx(LN(t.y));
	if (t.x > mx) t.x = mx;
	if (t.x < 0) t.x = 0;
	E.cur = t;
	if (!vert) E.want = dcol(LN(t.y), t.x);
}

static Pos next_word(Pos p)
{
	const Str *s = LN(p.y);
	int c = p.x < (int)s->len ? cls((uc)s->p[p.x]) : 0;
	if (c) while (p.x < (int)LN(p.y)->len && cls((uc)LN(p.y)->p[p.x]) == c) p.x++;
	for (;;) {
		s = LN(p.y);
		if (p.x >= (int)s->len) {
			if (p.y + 1 >= NL) { p.x = (int)s->len; return p; }
			p.y++;
			p.x = 0;
			if (!LN(p.y)->len) return p;      /* empty lines count as words */
			continue;
		}
		if (cls((uc)s->p[p.x]) == 0) p.x++;
		else break;
	}
	return p;
}

static Pos prev_word(Pos p)
{
	#define BACK() (p.x > 0 ? (p.x--, 1) : p.y > 0 ? (p.y--, p.x = (int)LN(p.y)->len, 1) : 0)
	if (!BACK()) return p;
	for (;;) {
		const Str *s = LN(p.y);
		if (p.x >= (int)s->len) {
			if (!s->len) return p;
			if (!BACK()) return p;
			continue;
		}
		if (cls((uc)s->p[p.x]) == 0) { if (!BACK()) return p; continue; }
		break;
	}
	#undef BACK
	const Str *s = LN(p.y);
	int c = cls((uc)s->p[p.x]);
	while (p.x > 0 && cls((uc)s->p[p.x - 1]) == c) p.x--;
	return p;
}

/* ---- search ---- */

static const char *search_in(const char *h, size_t hl, const char *q, size_t ql, int ic, size_t from)
{
	if (ql > hl) return NULL;
	for (size_t i = from; i + ql <= hl; i++) {
		size_t j = 0;
		for (; j < ql; j++) {
			char a = h[i + j], b = q[j];
			if (ic) { a = (char)tolower((uc)a); b = (char)tolower((uc)b); }
			if (a != b) break;
		}
		if (j == ql) return h + i;
	}
	return NULL;
}

static int find(const char *q, int fwd, Pos from, Pos *out)
{
	size_t ql = strlen(q);
	if (!ql) return 0;
	int ic = 1;                       /* smart case: any capital makes it exact */
	for (const char *c = q; *c; c++) if (isupper((uc)*c)) ic = 0;
	int n = NL;
	for (int d = 0; d <= n; d++) {
		int y = fwd ? (from.y + d) % n : ((from.y - d) % n + n) % n;
		const Str *s = LN(y);
		if (fwd) {
			size_t st = d == 0 ? (size_t)from.x + 1 : 0;
			if (st > s->len) continue;
			const char *r = search_in(s->p, s->len, q, ql, ic, st);
			if (r) { out->y = y; out->x = (int)(r - s->p); return 1; }
		} else {
			size_t lim = d == 0 ? (size_t)from.x : s->len + 1, st = 0;
			long best = -1;
			while (st <= s->len) {
				const char *r = search_in(s->p, s->len, q, ql, ic, st);
				if (!r) break;
				size_t pos = (size_t)(r - s->p);
				if (pos >= lim) break;
				best = (long)pos;
				st = pos + 1;
			}
			if (best >= 0) { out->y = y; out->x = (int)best; return 1; }
		}
	}
	return 0;
}

static int match_bracket(Pos p, Pos *out)
{
	const char *O = "([{", *C = ")]}";
	const Str *s = LN(p.y);
	int i = p.x;
	while (i < (int)s->len && !(s->p[i] && strchr("()[]{}", s->p[i]))) i++;
	if (i >= (int)s->len) return 0;
	char c = s->p[i];
	const char *o = strchr(O, c);
	int fwd = o != NULL;
	char open = fwd ? c : O[strchr(C, c) - C], close = fwd ? C[o - O] : c;
	int depth = 0, y = p.y, x = i;
	for (;;) {
		char ch = LN(y)->p[x];
		if (ch == open) depth += fwd ? 1 : -1;
		else if (ch == close) depth += fwd ? -1 : 1;
		if (!depth) { out->y = y; out->x = x; return 1; }
		if (fwd) {
			if (++x >= (int)LN(y)->len) {
				do { if (++y >= NL) return 0; } while (!LN(y)->len);
				x = 0;
			}
		} else if (--x < 0) {
			do { if (--y < 0) return 0; } while (!LN(y)->len);
			x = (int)LN(y)->len - 1;
		}
	}
}

/* ---- motions: shared by normal, visual and operators ---- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int motion(int k, int n, int hc, Pos *t, int *lw)
{
	int last = NL - 1, rows, cols;
	*t = E.cur;
	*lw = 0;
	switch (k) {
	case 'h': case K_LEFT:
		for (int i = 0; i < n; i++) t->x = pv(LN(t->y), t->x);
		return 1;
	case 'l': case K_RIGHT:
		for (int i = 0; i < n; i++) t->x = nx(LN(t->y), t->x);
		return 1;
	case 'j': case K_DOWN: case 'k': case K_UP: {
		int d = (k == 'j' || k == K_DOWN) ? n : -n;
		t->y = clampi(t->y + d, 0, last);
		t->x = xfromcol(LN(t->y), E.want);
		*lw = 1;
		return 1; }
	case K_PGUP: case K_PGDN: {
		term_size(&rows, &cols);
		int pg = (rows > 4 ? rows - 3 : 1) * n;
		t->y = clampi(t->y + (k == K_PGDN ? pg : -pg), 0, last);
		t->x = xfromcol(LN(t->y), E.want);
		*lw = 1;
		return 1; }
	case 'w': for (int i = 0; i < n; i++) *t = next_word(*t); return 1;
	case 'b': for (int i = 0; i < n; i++) *t = prev_word(*t); return 1;
	case '0': case K_HOME: t->x = 0; return 1;
	case '^': t->x = fnb(LN(t->y)); if (t->x > lastx(LN(t->y))) t->x = lastx(LN(t->y)); return 1;
	case '$': case K_END:
		t->y = t->y + n - 1 > last ? last : t->y + n - 1;
		t->x = (int)LN(t->y)->len;
		return 1;
	case 'G': t->y = hc ? clampi(n - 1, 0, last) : last; t->x = fnb(LN(t->y)); *lw = 1; return 1;
	case K_GG: t->y = hc ? clampi(n - 1, 0, last) : 0; t->x = fnb(LN(t->y)); *lw = 1; return 1;
	case '}':
		for (int i = 0; i < n; i++) {
			while (t->y < last && !LN(t->y)->len) t->y++;
			while (t->y < last && LN(t->y)->len) t->y++;
		}
		t->x = 0;
		return 1;
	case '{':
		for (int i = 0; i < n; i++) {
			while (t->y > 0 && !LN(t->y)->len) t->y--;
			while (t->y > 0 && LN(t->y)->len) t->y--;
		}
		t->x = 0;
		return 1;
	case '%': { Pos o; if (match_bracket(E.cur, &o)) *t = o; return 1; }
	case 'n': case 'N': {
		int f = (k == 'n') == E.search_fwd;
		for (int i = 0; i < n; i++) {
			Pos o;
			if (!find(E.last_search.p, f, *t, &o)) { setmsg("not found: %s", E.last_search.p); break; }
			*t = o;
		}
		return 1; }
	case '*': {
		const Str *s = LN(E.cur.y);
		int a = E.cur.x;
		while (a < (int)s->len && cls((uc)s->p[a]) != 1) a++;
		if (a >= (int)s->len) return 1;
		int b = a;
		while (a > 0 && cls((uc)s->p[a - 1]) == 1) a--;
		while (b < (int)s->len && cls((uc)s->p[b]) == 1) b++;
		str_truncate(&E.last_search, 0);
		str_add(&E.last_search, s->p + a, (size_t)(b - a));
		E.search_fwd = 1;
		Pos o;
		if (find(E.last_search.p, 1, (Pos){E.cur.y, a}, &o)) *t = o;
		return 1; }
	}
	return 0;
}

/* ---- registers and ranges ---- */

static void yank(const char *t, size_t n, int sys)
{
	if (!(sys || E.force_sys || SYNC_DELETES)) { clip_set_reg(t, n); return; }
	const char *how = clip_set_sys(t, n);
	int lines = 0;
	for (size_t i = 0; i < n; i++) if (t[i] == '\n') lines++;
	if (n && t[n - 1] == '\n') setmsg("copied %d line%s to system clipboard (%s)", lines, lines == 1 ? "" : "s", how);
	else setmsg("copied %zu bytes to system clipboard (%s)", n, how);
}

static void do_range(char o, Pos a, Pos b, int lw)
{
	if (pos_lt(b, a)) { Pos t = a; a = b; b = t; }
	Str t;
	str_init(&t);
	if (lw) {
		int y0 = a.y, y1 = b.y;
		for (int y = y0; y <= y1; y++) { str_add(&t, LN(y)->p, LN(y)->len); str_addc(&t, '\n'); }
		yank(t.p, t.len, o == 'y');
		str_free(&t);
		if (o == 'y') { place((Pos){y0, E.cur.y == y0 ? E.cur.x : 0}, 0); return; }
		if (o == 'c') {
			buf_erase(&E.buf, (Pos){y0, 0}, (Pos){y1, (int)LN(y1)->len}, NULL);
			E.mode = INSERT;
			place((Pos){y0, 0}, 0);
			return;
		}
		if (y1 + 1 < NL) buf_erase(&E.buf, (Pos){y0, 0}, (Pos){y1 + 1, 0}, NULL);
		else if (y0 > 0) buf_erase(&E.buf, (Pos){y0 - 1, (int)LN(y0 - 1)->len}, (Pos){y1, (int)LN(y1)->len}, NULL);
		else buf_erase(&E.buf, (Pos){0, 0}, (Pos){y1, (int)LN(y1)->len}, NULL);
		int y = y0 < NL ? y0 : NL - 1;
		place((Pos){y, fnb(LN(y))}, 0);
		return;
	}
	buf_text(&E.buf, a, b, &t);
	yank(t.p, t.len, o == 'y');
	str_free(&t);
	if (o == 'y') { place(a, 0); return; }
	buf_erase(&E.buf, a, b, NULL);
	if (o == 'c') E.mode = INSERT;
	place(a, 0);
}

static void indent(int y0, int y1, int dir)
{
	for (int y = y0; y <= y1; y++) {
		Str *s = LN(y);
		if (dir > 0) {
			if (!s->len) continue;
			if (EXPAND_TAB) { char sp[TAB_WIDTH + 1]; memset(sp, ' ', TAB_WIDTH); sp[TAB_WIDTH] = 0; insert_s((Pos){y, 0}, sp); }
			else insert_s((Pos){y, 0}, "\t");
		} else if (s->len && s->p[0] == '\t') {
			buf_erase(&E.buf, (Pos){y, 0}, (Pos){y, 1}, NULL);
		} else {
			int k = 0;
			while (k < TAB_WIDTH && k < (int)s->len && s->p[k] == ' ') k++;
			if (k) buf_erase(&E.buf, (Pos){y, 0}, (Pos){y, k}, NULL);
		}
	}
	place((Pos){y0, fnb(LN(y0))}, 0);
}

static void paste(int after)
{
	size_t n;
	const char *t = clip_get(&n);
	if (!n) { setmsg("nothing to paste"); return; }
	Str copy;                                   /* register may change under us */
	str_init(&copy);
	str_add(&copy, t, n);
	if (copy.p[n - 1] == '\n') {                /* whole lines */
		if (after) {
			Str body;
			str_init(&body);
			str_addc(&body, '\n');
			str_add(&body, copy.p, n - 1);
			buf_insert(&E.buf, (Pos){E.cur.y, (int)LN(E.cur.y)->len}, body.p, body.len);
			str_free(&body);
			place((Pos){E.cur.y + 1, 0}, 0);
		} else {
			buf_insert(&E.buf, (Pos){E.cur.y, 0}, copy.p, n);
			place((Pos){E.cur.y, 0}, 0);
		}
	} else {
		Pos p = E.cur;
		if (after && LN(E.cur.y)->len) p.x = nx(LN(E.cur.y), E.cur.x);
		Pos e = buf_insert(&E.buf, p, copy.p, n);
		place((Pos){e.y, pv(LN(e.y), e.x)}, 0);
	}
	str_free(&copy);
}

static void join(int n)
{
	for (int i = 0; i < n && E.cur.y + 1 < NL; i++) {
		Pos a = {E.cur.y, (int)LN(E.cur.y)->len};
		int k = fnb(LN(E.cur.y + 1));
		int sp = LN(E.cur.y)->len && k < (int)LN(E.cur.y + 1)->len;
		buf_erase(&E.buf, a, (Pos){E.cur.y + 1, k}, NULL);
		if (sp) insert_s(a, " ");
		E.cur = a;
	}
	place(E.cur, 0);
}

/* ---- ex commands ---- */

static int do_save(const char *p)
{
	char err[128];
	if (!p || !*p) { setmsg("no file name"); return 0; }
	if (!buf_save(&E.buf, p, err, sizeof err)) { setmsg("write failed: %s", err); return 0; }
	if (!E.buf.path) E.buf.path = xstrndup(p, strlen(p));
	setmsg("wrote %d lines to %s", NL, p);
	return 1;
}

static void ex(const char *c)
{
	while (*c == ' ' || *c == '\t') c++;
	if (!*c) return;
	if (isdigit((uc)*c)) {
		place((Pos){atoi(c) - 1, 0}, 0);
		place((Pos){E.cur.y, fnb(LN(E.cur.y))}, 0);
		return;
	}
	char name[32];
	size_t nlen = strcspn(c, " ");
	snprintf(name, sizeof name, "%.*s", (int)nlen, c);
	const char *arg = c + nlen;
	while (*arg == ' ') arg++;
	int bang = 0;
	size_t l = strlen(name);
	if (l && name[l - 1] == '!') { bang = 1; name[l - 1] = 0; }

	const char *file = *arg ? arg : E.buf.path;
	if (!strcmp(name, "w") || !strcmp(name, "write")) do_save(file);
	else if (!strcmp(name, "q") || !strcmp(name, "quit")) {
		if (buf_dirty(&E.buf) && !bang) setmsg("unsaved changes (:q! discards, :wq saves)");
		else E.quit = 1;
	} else if (!strcmp(name, "wq") || !strcmp(name, "x")) {
		if (do_save(file)) E.quit = 1;
	} else setmsg("unknown command: %s", name);
}

/* ---- drawing ---- */

static void draw(void);

static int prompt(const char *label, Str *out)
{
	int ok = 0, inpaste = 0;
	E.prompting = 1;
	str_truncate(&E.pl, 0); str_adds(&E.pl, label);
	str_truncate(&E.pt, 0);
	for (;;) {
		draw();
		int k = term_read_key();
		if (k == K_RESIZE || k == K_NONE) continue;
		if (k == K_EOF || k == K_ESC) break;
		if (k == K_PASTE_BEGIN) { inpaste = 1; continue; }
		if (k == K_PASTE_END) { inpaste = 0; continue; }
		if (k == 13 || k == 10) { if (inpaste) continue; ok = 1; break; }
		if (k == 127 || k == 8) {
			if (!E.pt.len) break;
			str_truncate(&E.pt, (size_t)pv(&E.pt, (int)E.pt.len));
			continue;
		}
		if (k >= 32 && k < K_BASE) { char u[4]; str_add(&E.pt, u, (size_t)enc(k, u)); }
	}
	E.prompting = 0;
	str_truncate(out, 0);
	str_add(out, E.pt.p, E.pt.len);
	return ok;
}

/* ---- normal mode ---- */

static void reset(void) { E.op = 0; E.gp = 0; E.rp = 0; E.count = 0; E.opcount = 0; }

static void normal(int k)
{
	if (E.rp) {
		E.rp = 0;
		int n = E.count ? E.count : 1;
		E.count = 0;
		if (k >= 32 && k < K_BASE) {
			Str *s = LN(E.cur.y);
			Pos e = E.cur;
			int i = 0;
			for (; i < n && e.x < (int)s->len; i++) e.x = nx(s, e.x);
			if (i == n) {
				buf_erase(&E.buf, E.cur, e, NULL);
				char u[4];
				int ul = enc(k, u);
				Str r;
				str_init(&r);
				for (int j = 0; j < n; j++) str_add(&r, u, (size_t)ul);
				Pos z = buf_insert(&E.buf, E.cur, r.p, r.len);
				str_free(&r);
				place((Pos){z.y, pv(LN(z.y), z.x)}, 0);
			}
		}
		return;
	}
	if ((k >= '1' && k <= '9') || (k == '0' && E.count > 0)) { E.count = E.count * 10 + (k - '0'); return; }

	int n = E.count ? E.count : 1;
	if (E.opcount) n *= E.opcount;
	int hc = E.count > 0 || E.opcount > 0;
	if (k == K_ESC) { reset(); return; }

	int mk = k;
	if (k == 'g' && !E.gp) { E.gp = 1; return; }
	if (E.gp) {
		E.gp = 0;
		if (k == 'g') mk = K_GG;
		else { reset(); return; }
	}

	Pos t;
	int lw;
	Str *cs = LN(E.cur.y);
	if (E.op == 'c' && mk == 'w' && E.cur.x < (int)cs->len && cls((uc)cs->p[E.cur.x]) != 0) {
		/* cw acts like ce, doesn't eat the whitespace after the word */
		t = E.cur;
		int c = cls((uc)cs->p[E.cur.x]);
		while (t.x < (int)cs->len && cls((uc)cs->p[t.x]) == c) t.x++;
		do_range('c', E.cur, t, 0);
		reset();
		return;
	}
	if (motion(mk, n, hc, &t, &lw)) {
		if (E.op == 'd' || E.op == 'y' || E.op == 'c') {
			if (mk == 'w' && t.y > E.cur.y) t = (Pos){E.cur.y, (int)cs->len};   /* dw stops at eol */
			char o = E.op;
			reset();
			do_range(o, E.cur, t, lw);
		} else if (E.op) {
			reset();
		} else {
			int vert = mk == 'j' || mk == 'k' || mk == K_UP || mk == K_DOWN || mk == K_PGUP || mk == K_PGDN;
			place(t, vert);
			if (mk == '$' || mk == K_END) E.want = INT_MAX;
			reset();
		}
		return;
	}
	if (E.op && k == E.op) {                   /* dd yy cc >> << */
		int y1 = E.cur.y + n - 1 < NL - 1 ? E.cur.y + n - 1 : NL - 1;
		char o = E.op;
		reset();
		if (o == '>' || o == '<') indent(E.cur.y, y1, o == '>' ? 1 : -1);
		else do_range(o, (Pos){E.cur.y, 0}, (Pos){y1, 0}, 1);
		return;
	}
	if (E.op) { reset(); return; }

	int saved = hc ? n : 0;
	E.count = 0;
	switch (k) {
	case 'd': case 'y': case 'c': case '>': case '<': E.op = (char)k; E.opcount = saved; break;
	case 'i': E.mode = INSERT; break;
	case 'a': E.mode = INSERT; if (cs->len) E.cur.x = nx(cs, E.cur.x); break;
	case 'I': E.mode = INSERT; E.cur.x = fnb(cs); break;
	case 'A': E.mode = INSERT; E.cur.x = (int)cs->len; break;
	case 'o': case 'O': {
		Str t2;
		str_init(&t2);
		size_t ind = AUTO_INDENT ? (size_t)fnb(cs) : 0;
		E.mode = INSERT;
		if (k == 'o') {
			str_addc(&t2, '\n');
			str_add(&t2, cs->p, ind);
			Pos at = {E.cur.y, (int)cs->len};
			E.cur = buf_insert(&E.buf, at, t2.p, t2.len);
		} else {
			str_add(&t2, cs->p, ind);
			str_addc(&t2, '\n');
			buf_insert(&E.buf, (Pos){E.cur.y, 0}, t2.p, t2.len);
			E.cur.x = (int)ind;
		}
		str_free(&t2);
		break; }
	case 'x': {
		Pos e = E.cur;
		for (int i = 0; i < n && e.x < (int)cs->len; i++) e.x = nx(cs, e.x);
		if (!pos_eq(e, E.cur)) {
			Str d;
			str_init(&d);
			buf_erase(&E.buf, E.cur, e, &d);
			yank(d.p, d.len, 0);
			str_free(&d);
			place(E.cur, 0);
		}
		break; }
	case 'D': do_range('d', E.cur, (Pos){E.cur.y, (int)cs->len}, 0); break;
	case 'C': do_range('c', E.cur, (Pos){E.cur.y, (int)cs->len}, 0); break;
	case 'Y': do_range('y', (Pos){E.cur.y, 0}, (Pos){E.cur.y + n - 1 < NL - 1 ? E.cur.y + n - 1 : NL - 1, 0}, 1); break;
	case 'p': paste(1); break;
	case 'P': paste(0); break;
	case 'J': join(n > 1 ? n - 1 : 1); break;
	case 'r': E.rp = 1; E.count = saved; break;
	case 'u': {
		int done = 0;
		buf_end(&E.buf, E.cur);
		for (int i = 0; i < n; i++) { Pos c; if (!buf_undo(&E.buf, &c)) break; place(c, 0); done++; }
		if (done) setmsg("undo (%zu left, %zu redo)", E.buf.nundo, E.buf.nredo);
		else setmsg("already at oldest change");
		break; }
	case 18: {                                 /* ctrl-r */
		int done = 0;
		buf_end(&E.buf, E.cur);
		for (int i = 0; i < n; i++) { Pos c; if (!buf_redo(&E.buf, &c)) break; place(c, 0); done++; }
		if (done) setmsg("redo (%zu more)", E.buf.nredo);
		else setmsg("already at newest change");
		break; }
	case 'v': E.mode = VISUAL; E.vstart = E.cur; break;
	case 'V': E.mode = VLINE; E.vstart = E.cur; break;
	case ':': { Str c; str_init(&c); if (prompt(":", &c)) ex(c.p); str_free(&c); break; }
	case '/': case '?': {
		Str q;
		str_init(&q);
		if (prompt(k == '/' ? "/" : "?", &q)) {
			if (q.len) { str_truncate(&E.last_search, 0); str_add(&E.last_search, q.p, q.len); }
			E.search_fwd = k == '/';
			Pos o;
			if (find(E.last_search.p, E.search_fwd, E.cur, &o)) place(o, 0);
			else setmsg("not found: %s", E.last_search.p);
		}
		str_free(&q);
		break; }
	}
}

static void visual(int k)
{
	if ((k >= '1' && k <= '9') || (k == '0' && E.count > 0)) { E.count = E.count * 10 + (k - '0'); return; }
	int n = E.count ? E.count : 1, hc = E.count > 0;
	E.count = 0;
	if (k == 'g' && !E.gp) { E.gp = 1; return; }
	int mk = k;
	if (E.gp) { E.gp = 0; if (k == 'g') mk = K_GG; else return; }

	if (k == K_ESC || (k == 'v' && E.mode == VISUAL) || (k == 'V' && E.mode == VLINE)) {
		E.mode = NORMAL;
		place(E.cur, 0);
		return;
	}
	if (k == 'v') { E.mode = VISUAL; return; }
	if (k == 'V') { E.mode = VLINE; return; }
	if (k == 'o') { Pos t = E.vstart; E.vstart = E.cur; E.cur = t; E.want = dcol(LN(E.cur.y), E.cur.x); return; }

	int copy = VISUAL_CTRL_COPY && k == 3, cut = VISUAL_CTRL_COPY && k == 24;
	if (copy || cut || k == 'd' || k == 'x' || k == 'y' || k == 'c' || k == '>' || k == '<') {
		Pos a = E.vstart, b = E.cur;
		if (pos_lt(b, a)) { Pos t = a; a = b; b = t; }
		int lw = E.mode == VLINE;
		E.mode = NORMAL;
		if (k == '>' || k == '<') { indent(a.y, b.y, k == '>' ? 1 : -1); return; }
		if (!lw && b.x < (int)LN(b.y)->len) b.x = nx(LN(b.y), b.x);   /* selection is inclusive */
		char o = (copy || k == 'y') ? 'y' : (cut || k == 'x') ? 'd' : (char)k;
		E.force_sys = copy || cut;
		do_range(o, a, b, lw);
		E.force_sys = 0;
		return;
	}
	Pos t;
	int lw;
	if (motion(mk, n, hc, &t, &lw)) {
		int vert = mk == 'j' || mk == 'k' || mk == K_UP || mk == K_DOWN || mk == K_PGUP || mk == K_PGDN;
		place(t, vert);
		if (mk == '$' || mk == K_END) E.want = INT_MAX;
	}
}

/* ---- insert mode ---- */

static void insert_key(int k)
{
	Str *l = LN(E.cur.y);
	if (k == K_ESC) {
		buf_end(&E.buf, E.cur);
		E.mode = NORMAL;
		if (E.cur.x > 0) E.cur.x = pv(l, E.cur.x);
		place(E.cur, 0);
		return;
	}
	if (k == 13 || k == 10) {
		Str t;
		str_init(&t);
		str_addc(&t, '\n');
		if (AUTO_INDENT) {
			int ind = fnb(l);
			str_add(&t, l->p, (size_t)(ind < E.cur.x ? ind : E.cur.x));
		}
		E.cur = buf_insert(&E.buf, E.cur, t.p, t.len);
		str_free(&t);
		E.want = dcol(LN(E.cur.y), E.cur.x);
		return;
	}
	if (k == 127 || k == 8) {
		if (E.cur.x > 0) {
			Pos a = {E.cur.y, pv(l, E.cur.x)};
			buf_erase(&E.buf, a, E.cur, NULL);
			E.cur = a;
		} else if (E.cur.y > 0) {
			Pos a = {E.cur.y - 1, (int)LN(E.cur.y - 1)->len};
			buf_erase(&E.buf, a, E.cur, NULL);
			E.cur = a;
		}
		E.want = dcol(LN(E.cur.y), E.cur.x);
		return;
	}
	if (k == K_DEL) {
		if (E.cur.x < (int)l->len) buf_erase(&E.buf, E.cur, (Pos){E.cur.y, nx(l, E.cur.x)}, NULL);
		else if (E.cur.y + 1 < NL) buf_erase(&E.buf, E.cur, (Pos){E.cur.y + 1, 0}, NULL);
		return;
	}
	if (k == 9) {
		if (EXPAND_TAB) {
			char sp[TAB_WIDTH + 1];
			int w = TAB_WIDTH - dcol(l, E.cur.x) % TAB_WIDTH;
			memset(sp, ' ', (size_t)w);
			sp[w] = 0;
			E.cur = insert_s(E.cur, sp);
		} else E.cur = insert_s(E.cur, "\t");
		E.want = dcol(LN(E.cur.y), E.cur.x);
		return;
	}
	if (k == K_UP || k == K_DOWN || k == K_LEFT || k == K_RIGHT || k == K_HOME || k == K_END || k == K_PGUP || k == K_PGDN) {
		Pos t;
		int lw;
		buf_end(&E.buf, E.cur);          /* moving ends the undo step, like vim */
		if (motion(k, 1, 0, &t, &lw)) place(t, k == K_UP || k == K_DOWN || k == K_PGUP || k == K_PGDN);
		return;
	}
	if (k >= 32 && k < K_BASE && k != 127) {
		char u[4];
		int ul = enc(k, u);
		E.cur = buf_insert(&E.buf, E.cur, u, (size_t)ul);
		E.want = dcol(LN(E.cur.y), E.cur.x);
	}
}

/* terminal paste: literal, one undo step, no auto-indent */
static void bracketed_paste(void)
{
	Str s;
	str_init(&s);
	for (;;) {
		int k = term_read_key();
		if (k == K_PASTE_END || k == K_EOF) break;
		if (k == 13 || k == 10) str_addc(&s, '\n');
		else if (k == 9) str_addc(&s, '\t');
		else if (k >= 32 && k < K_BASE) { char u[4]; str_add(&s, u, (size_t)enc(k, u)); }
	}
	if (s.len) {
		int m = E.mode;
		if (m == VISUAL || m == VLINE) E.mode = NORMAL;
		Pos p = E.cur;
		if (E.mode == NORMAL && LN(E.cur.y)->len) p.x = nx(LN(E.cur.y), E.cur.x);
		Pos e = buf_insert(&E.buf, p, s.p, s.len);
		if (m == INSERT) { E.cur = e; E.want = dcol(LN(e.y), e.x); }
		else place((Pos){e.y, pv(LN(e.y), e.x)}, 0);
	}
	str_free(&s);
}

/* ---- screen ---- */

static void draw(void)
{
	int rows, cols;
	term_size(&rows, &cols);
	if (rows < 4) rows = 4;
	if (cols < 10) cols = 10;
	int th = rows - 2;
	int gw = 0;
	if (LINE_NUMBERS) { char b[16]; gw = snprintf(b, sizeof b, "%d", NL) + 1; }
	int tw = cols - gw > 1 ? cols - gw : 1;

	int m = SCROLL_MARGIN < (th - 1) / 2 ? SCROLL_MARGIN : (th - 1) / 2;
	if (E.cur.y < E.top + m) E.top = E.cur.y - m > 0 ? E.cur.y - m : 0;
	if (E.cur.y >= E.top + th - m) E.top = E.cur.y - th + m + 1;
	E.top = clampi(E.top, 0, NL - 1);
	int cx = dcol(LN(E.cur.y), E.cur.x);
	if (cx < E.left) E.left = cx;
	if (cx >= E.left + tw) E.left = cx - tw + 1;

	int sel = E.mode == VISUAL || E.mode == VLINE;
	Pos sa = E.vstart, sb = E.cur;
	if (pos_lt(sb, sa)) { Pos t = sa; sa = sb; sb = t; }
	if (sel && E.mode == VISUAL && sb.x < (int)LN(sb.y)->len) sb.x = nx(LN(sb.y), sb.x);

	Str o;
	str_init(&o);
	str_adds(&o, "\x1b[?25l");
	for (int r = 0; r < th; r++) {
		int y = E.top + r;
		str_addf(&o, "\x1b[%d;1H\x1b[K", r + 1);
		if (y >= NL) continue;
		if (gw) {
			str_adds(&o, SGR_GUTTER);
			str_addf(&o, "%*d ", gw - 1, y + 1);
			if (*SGR_GUTTER) str_adds(&o, SGR_RESET);
		}
		const Str *s = LN(y);
		int col = 0, inv = 0;
		size_t i = 0;
		while (i < s->len && col < E.left + tw) {
			size_t len = (size_t)nx(s, (int)i) - i;
			int tab = s->p[i] == '\t';
			int w = tab ? TAB_WIDTH - col % TAB_WIDTH : 1;
			int ctl = (uc)s->p[i] < 32 && !tab;
			Pos pp = {y, (int)i};
			int in = sel && (E.mode == VLINE ? (y >= sa.y && y <= sb.y) : (pos_lt(pp, sb) && !pos_lt(pp, sa)));
			if (col >= E.left && col + w <= E.left + tw) {
				if (in != inv) { str_adds(&o, in ? SGR_SELECT : SGR_RESET); inv = in; }
				if (tab) for (int j = 0; j < w; j++) str_addc(&o, ' ');
				else if (ctl) str_addc(&o, '?');
				else str_add(&o, s->p + i, len);
			}
			col += w;
			i += len;
		}
		if (inv) str_adds(&o, SGR_RESET);
	}

	static const char *names[] = {"NORMAL", "INSERT", "VISUAL", "V-LINE"};
	char lft[1024], rgt[64];
	snprintf(lft, sizeof lft, " %s  %s%s", names[E.mode], E.buf.path ? E.buf.path : "[No Name]", buf_dirty(&E.buf) ? " [+]" : "");
	int rl = snprintf(rgt, sizeof rgt, "%d/%d:%d ", E.cur.y + 1, NL, cx + 1);
	int ll = (int)strlen(lft);
	if (ll + rl > cols) { ll = cols - rl > 0 ? cols - rl : 0; lft[ll] = 0; }
	str_addf(&o, "\x1b[%d;1H%s%s", rows - 1, SGR_STATUS, lft);
	for (int i = ll + rl; i < cols; i++) str_addc(&o, ' ');
	str_adds(&o, rgt);
	str_adds(&o, SGR_RESET);

	str_addf(&o, "\x1b[%d;1H\x1b[K", rows);
	if (E.prompting) { str_add(&o, E.pl.p, E.pl.len); str_add(&o, E.pt.p, E.pt.len); }
	else str_add(&o, msg, strlen(msg) < (size_t)cols ? strlen(msg) : (size_t)cols);

	if (E.prompting) str_addf(&o, "\x1b[%d;%dH", rows, (int)E.pl.len + dcol(&E.pt, (int)E.pt.len) + 1);
	else str_addf(&o, "\x1b[%d;%dH", E.cur.y - E.top + 1, gw + cx - E.left + 1);
	str_adds(&o, E.mode == INSERT ? "\x1b[6 q" : "\x1b[2 q");
	str_adds(&o, "\x1b[?25h");
	term_write(o.p, o.len);
	str_free(&o);
}

/* terminal went away with unsaved work, leave something behind */
static void emergency_dump(void)
{
	if (!buf_dirty(&E.buf) || !E.buf.path) return;
	char path[4096], err[64];
	snprintf(path, sizeof path, "%s.hdle-recover", E.buf.path);
	buf_save(&E.buf, path, err, sizeof err);
}

static void run(void)
{
	for (;;) {
		term_resized = 0;
		draw();
		int k = term_read_key();
		if (k == K_RESIZE) { term_write("\x1b[2J", 4); continue; }
		if (k == K_EOF) { emergency_dump(); return; }
		if (k == K_NONE) continue;
		msg[0] = 0;
		buf_begin(&E.buf, E.cur);
		if (k == K_PASTE_BEGIN) bracketed_paste();
		else if (k == K_PASTE_END) { }
		else if (E.mode == INSERT) insert_key(k);
		else if (E.mode == NORMAL) normal(k);
		else visual(k);
		if (E.mode != INSERT) buf_end(&E.buf, E.cur);
		if (E.quit) return;
	}
}

int main(int argc, char **argv)
{
	if (argc > 1 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version"))) {
		printf("%s %s\n", HDLE_NAME, HDLE_VERSION);
		return 0;
	}
	if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
		puts("usage: hdle [file]");
		return 0;
	}
	if (!isatty(0) || !isatty(1)) {
		fputs("hdle: stdin and stdout must be a terminal\n", stderr);
		return 1;
	}
	buf_init(&E.buf);
	str_init(&E.last_search);
	str_init(&E.pl);
	str_init(&E.pt);
	E.search_fwd = 1;
	if (argc > 1) {
		char err[128];
		if (!buf_load(&E.buf, argv[1], err, sizeof err)) {
			fprintf(stderr, "hdle: %s: %s\n", argv[1], err);
			return 1;
		}
	}
	term_enable();
	run();
	term_restore();
	return 0;
}
