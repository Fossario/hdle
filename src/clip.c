#define _DEFAULT_SOURCE
#include "clip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "term.h"
#include "util.h"

static Str reg, last_synced;
static int ready;

static struct { const char *w, *r, *name; } be;
static int detected;
static char wcmd[128];

static void init(void)
{
	if (ready) return;
	str_init(&reg);
	str_init(&last_synced);
	ready = 1;
}

static int in_path(const char *name)
{
	const char *path = getenv("PATH");
	if (!path) return 0;
	char *dup = xstrndup(path, strlen(path));
	int found = 0;
	for (char *d = strtok(dup, ":"); d && !found; d = strtok(NULL, ":")) {
		char full[4096];
		snprintf(full, sizeof full, "%s/%s", d, name);
		found = access(full, X_OK) == 0;
	}
	free(dup);
	return found;
}

static void detect(void)
{
	if (detected) return;
	detected = 1;
	if (getenv("WAYLAND_DISPLAY") && in_path("wl-copy") && in_path("wl-paste")) {
		be.w = "wl-copy >/dev/null 2>&1";
		be.r = "wl-paste -n 2>/dev/null";
		be.name = "wl-copy";
	} else if (getenv("DISPLAY") && in_path("xclip")) {
		be.w = "xclip -selection clipboard -in >/dev/null 2>&1";
		be.r = "xclip -selection clipboard -out 2>/dev/null";
		be.name = "xclip";
	} else if (getenv("DISPLAY") && in_path("xsel")) {
		be.w = "xsel -b -i >/dev/null 2>&1";
		be.r = "xsel -b -o 2>/dev/null";
		be.name = "xsel";
	}
	/* setsid so the selection owner outlives us and the tty */
	if (be.w) snprintf(wcmd, sizeof wcmd, "%s%s", in_path("setsid") ? "setsid " : "", be.w);
}

/* over ssh the local tools would talk to the wrong machine */
static int remote(void) { return getenv("SSH_CONNECTION") != NULL; }

static void b64(Str *o, const char *s, size_t n)
{
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i = 0;
	for (; i + 2 < n; i += 3) {
		unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8) | (unsigned char)s[i + 2];
		str_addc(o, T[v >> 18]); str_addc(o, T[(v >> 12) & 63]);
		str_addc(o, T[(v >> 6) & 63]); str_addc(o, T[v & 63]);
	}
	if (i + 1 == n) {
		unsigned v = (unsigned char)s[i] << 16;
		str_addc(o, T[v >> 18]); str_addc(o, T[(v >> 12) & 63]); str_adds(o, "==");
	} else if (i + 2 == n) {
		unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8);
		str_addc(o, T[v >> 18]); str_addc(o, T[(v >> 12) & 63]); str_addc(o, T[(v >> 6) & 63]); str_addc(o, '=');
	}
}

void clip_set_reg(const char *s, size_t n)
{
	init();
	str_truncate(&reg, 0);
	str_add(&reg, s, n);
}

const char *clip_set_sys(const char *s, size_t n)
{
	init();
	detect();
	clip_set_reg(s, n);
	str_truncate(&last_synced, 0);
	str_add(&last_synced, s, n);

	if (be.w && !remote()) {
		FILE *p = popen(wcmd, "w");
		if (p) {
			fwrite(s, 1, n, p);
			if (pclose(p) == 0) return be.name;
		}
	}
	/* osc 52, the terminal has to support it */
	Str o;
	str_init(&o);
	str_adds(&o, "\x1b]52;c;");
	b64(&o, s, n);
	str_addc(&o, '\a');
	term_write(o.p, o.len);
	str_free(&o);
	if (remote()) return "OSC 52 via terminal";
	if (be.w) return "OSC 52, clipboard tool failed";
	return "OSC 52 only, install wl-clipboard or xclip for reliable system copy";
}

const char *clip_get(size_t *n)
{
	init();
	detect();
	if (be.r && !remote()) {
		FILE *p = popen(be.r, "r");
		if (p) {
			Str t;
			str_init(&t);
			char buf[4096];
			size_t k;
			while ((k = fread(buf, 1, sizeof buf, p)) > 0) str_add(&t, buf, k);
			pclose(p);
			if (t.len && (t.len != last_synced.len || memcmp(t.p, last_synced.p, t.len))) {
				str_truncate(&last_synced, 0);
				str_add(&last_synced, t.p, t.len);
				clip_set_reg(t.p, t.len);
			}
			str_free(&t);
		}
	}
	*n = reg.len;
	return reg.p;
}
