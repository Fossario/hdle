#ifndef TERM_H
#define TERM_H
#include <signal.h>
#include <stddef.h>

/* plain unicode code points come back as themselves, everything else is above K_BASE */
enum {
	K_NONE = 0, K_ESC = 27, K_BASE = 0x200000,
	K_UP, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN, K_DEL,
	K_PASTE_BEGIN, K_PASTE_END, K_RESIZE, K_EOF
};

extern volatile sig_atomic_t term_resized;

void term_enable(void);
void term_restore(void);
void term_size(int *rows, int *cols);
void term_write(const char *p, size_t n);
int  term_read_key(void);

#endif
