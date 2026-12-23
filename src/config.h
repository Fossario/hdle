/* compile-time settings. edit, rebuild. patches mostly touch this file. */
#ifndef CONFIG_H
#define CONFIG_H

#define HDLE_NAME     "HDLE"
#define HDLE_VERSION  "0.3"

#define TAB_WIDTH       4
#define EXPAND_TAB      0
#define AUTO_INDENT     1
#define LINE_NUMBERS    1
#define SCROLL_MARGIN   3

/* 1: d/x/c also overwrite the system clipboard, not just y */
#define SYNC_DELETES    0
/* visual mode: ctrl-c copies, ctrl-x cuts. raw mode, so no SIGINT involved */
#define VISUAL_CTRL_COPY 1

/* all terminal attributes live here, a theme patch only needs to touch this block */
#define SGR_STATUS  "\x1b[7m"
#define SGR_SELECT  "\x1b[7m"
#define SGR_GUTTER  ""
#define SGR_RESET   "\x1b[0m"

#endif
