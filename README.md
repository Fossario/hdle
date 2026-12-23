# HDLE

A small modal terminal editor for Linux, written in C. It's roughly vi-like,
but with a plain linear undo history, a clipboard that talks to the system, and
no scripting language.

I wrote it because I wanted something between nano and vim: quick to open, no
plugin ecosystem to maintain, and copy/paste that just works.

    make
    ./hdle notes.txt
    sudo make install     # optional, goes to /usr/local/bin

No dependencies besides a C11 compiler and a POSIX system. About 1800 lines of C including headers.

## What it does

- Modes: normal, insert, visual (char and line).
- Undo and redo with no depth limit. One insert session is one undo step.
  Undoing back to the last save clears the modified flag.
- Counts and operators work like you'd expect: `3dd`, `d2w`, `c$`, `5j`, `12G`.
- Search with `/ ? n N *`. Lowercase queries ignore case, a capital makes it
  exact. Plain text only, no regex.
- Saves are written to a temp file and renamed, so a crash mid-write can't
  leave you with half a file. Mode and owner are kept, symlinks are followed,
  CRLF files stay CRLF.
- If the terminal disappears with unsaved changes, the buffer is written to
  `<file>.hdle-recover`.
- UTF-8 is handled for movement and editing. Wide (CJK) characters are drawn as
  one cell, so alignment will be off for those.

Full key list is in [KEYS.txt](KEYS.txt).

## Clipboard

Select something in visual mode and press `Ctrl-C` (or `y`), then paste it
anywhere. `Ctrl-X` cuts. `p` pastes from the system clipboard if another program
changed it, otherwise from HDLE's last yank or delete.

`Ctrl-Shift-C` can't be used for this: the terminal emulator grabs it and never
passes it to the program. Plain `Ctrl-C` is free in visual mode because HDLE puts
the terminal in raw mode, so it never turns into SIGINT.

Copying goes through `wl-copy`, `xclip` or `xsel`, whichever is installed. Over
SSH, or if none of them is there, it falls back to the OSC 52 escape sequence,
which only some terminals support (GNOME Terminal doesn't). The status line
tells you which one was used, so if a copy doesn't show up elsewhere, look
there first.

Deleting (`d`, `x`, `c`) doesn't touch the system clipboard, so you don't lose
what you copied. Set `SYNC_DELETES` in `src/config.h` if you want it to.

Pasting with the terminal's own shortcut (Ctrl-Shift-V) works too and is
treated as one undo step with no auto-indent.

## Keybinding policy

Insert mode binds no Ctrl or Alt keys at all, just typing, arrows, Home/End,
Del, Backspace, Tab, Enter and Esc. Commands live in normal mode. The only
chords are `Ctrl-R` (redo, normal mode) and `Ctrl-C` / `Ctrl-X` (visual mode).
tmux and screen prefixes and the terminal's own shortcuts are left alone.

## Configuration

There's no config file. Edit `src/config.h` and rebuild: tab width, expand tabs,
auto-indent, line numbers, scroll margin, the clipboard options, and all colours
and attributes.

## Patches

The base is meant to stay small. Extra features are meant to be shipped as
patches against it, see [patches/](patches/). There is one example.

## Tests

    make test

Drives the real binary through a pty and checks the files it writes. If `xclip`
and `Xvfb` are installed it also checks the system clipboard against a real X
server. The suite and a batch of random key sequences also ran clean under
AddressSanitizer and UBSan.

## Not done

- One buffer, one file per process.
- No `.` repeat, no macros, no regex search or replace.
- No syntax highlighting. Terminal colours are in `config.h` if you want to add some.
- Undo is linear, there's no undo tree.
- Mouse is not supported.
- Only tested on Linux, and so far mostly through the pty test suite, so real terminal
  coverage is thin. If something renders or behaves oddly in your terminal, open an issue
  with the terminal name.
