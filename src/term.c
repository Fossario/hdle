#define _DEFAULT_SOURCE
#include "term.h"
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

volatile sig_atomic_t term_resized;
static struct termios orig;
static int active;

void term_write(const char *p, size_t n)
{
	while (n) {
		ssize_t w = write(1, p, n);
		if (w < 0) { if (errno == EINTR) continue; return; }
		p += w; n -= (size_t)w;
	}
}

void term_restore(void)
{
	static const char seq[] = "\x1b[0 q\x1b[?2004l\x1b[?25h\x1b[?1049l";
	if (!active) return;
	active = 0;
	term_write(seq, sizeof seq - 1);
	tcsetattr(0, TCSAFLUSH, &orig);
}

static void on_fatal(int sig)
{
	term_restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

static void on_winch(int sig) { (void)sig; term_resized = 1; }

void term_enable(void)
{
	tcgetattr(0, &orig);
	struct termios r = orig;
	/* no ISIG/IXON/IEXTEN: ctrl-c, z, s, q, v reach us as plain bytes */
	r.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
	r.c_oflag &= ~OPOST;
	r.c_cflag |= CS8;
	r.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
	r.c_cc[VMIN] = 1;
	r.c_cc[VTIME] = 0;
	tcsetattr(0, TCSAFLUSH, &r);
	active = 1;
	term_write("\x1b[?1049h\x1b[?2004h", 16);   /* alt screen, bracketed paste */

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_winch;           /* no SA_RESTART, we want read() to be interrupted */
	sigaction(SIGWINCH, &sa, NULL);
	int fatal[] = {SIGTERM, SIGHUP, SIGINT, SIGSEGV, SIGABRT, SIGBUS, SIGFPE};
	for (size_t i = 0; i < sizeof fatal / sizeof *fatal; i++) signal(fatal[i], on_fatal);
	atexit(term_restore);
}

void term_size(int *rows, int *cols)
{
	struct winsize ws;
	if (ioctl(1, TIOCGWINSZ, &ws) < 0 || !ws.ws_col) { *rows = 24; *cols = 80; return; }
	*rows = ws.ws_row;
	*cols = ws.ws_col;
}

/* returns a byte, or -1 timeout, -2 eof/error, -3 interrupted by resize */
static unsigned char ibuf[8192];
static size_t ipos, ilen;

static int rd(int timeout)
{
	if (ipos < ilen) return ibuf[ipos++];
	for (;;) {
		struct pollfd p = {0, POLLIN, 0};
		int r = poll(&p, 1, timeout < 0 ? 200 : timeout);
		if (r < 0) {
			if (errno == EINTR) { if (term_resized) return -3; continue; }
			return -2;
		}
		if (r == 0) {
			if (timeout >= 0) return -1;
			if (term_resized) return -3;
			continue;
		}
		break;
	}
	ssize_t n = read(0, ibuf, sizeof ibuf);
	if (n < 0) return errno == EINTR ? -3 : -2;
	if (n == 0) return -2;
	ilen = (size_t)n;
	ipos = 1;
	return ibuf[0];
}

static int pushback = -1;

int term_read_key(void)
{
	int c;
	if (pushback >= 0) { c = pushback; pushback = -1; }
	else {
		c = rd(-1);
		if (c == -2) return K_EOF;
		if (c == -3) return K_RESIZE;
	}

	if (c == 27) {
		int d = rd(25);
		if (d < 0) return K_ESC;
		if (d == '[') {
			char num[16];
			size_t nn = 0;
			int f;
			for (;;) {
				f = rd(25);
				if (f < 0) return K_ESC;
				if (f >= 0x40 && f <= 0x7e) break;
				if (nn < sizeof num - 1) num[nn++] = (char)f;
			}
			num[nn] = 0;
			switch (f) {
			case 'A': return K_UP;
			case 'B': return K_DOWN;
			case 'C': return K_RIGHT;
			case 'D': return K_LEFT;
			case 'H': return K_HOME;
			case 'F': return K_END;
			case '~':
				switch (atoi(num)) {
				case 1: case 7: return K_HOME;
				case 4: case 8: return K_END;
				case 3: return K_DEL;
				case 5: return K_PGUP;
				case 6: return K_PGDN;
				case 200: return K_PASTE_BEGIN;
				case 201: return K_PASTE_END;
				}
			}
			return K_NONE;
		}
		if (d == 'O') {
			switch (rd(25)) {
			case 'A': return K_UP;
			case 'B': return K_DOWN;
			case 'C': return K_RIGHT;
			case 'D': return K_LEFT;
			case 'H': return K_HOME;
			case 'F': return K_END;
			}
			return K_NONE;
		}
		pushback = d;       /* alt-x arrives as esc x, treat it as exactly that */
		return K_ESC;
	}

	if (c >= 0xC0) {
		int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
		int cp = c & (n == 1 ? 0x1F : n == 2 ? 0x0F : 0x07);
		for (int i = 0; i < n; i++) {
			int e = rd(25);
			if (e < 0 || (e & 0xC0) != 0x80) return K_NONE;
			cp = (cp << 6) | (e & 0x3F);
		}
		return cp;
	}
	if (c >= 0x80) return K_NONE;
	return c;
}
