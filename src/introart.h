/*
 * introart.h -- the intro's background compositions.
 *
 * No engine types on purpose: the same file compiles into the game and into
 * tools/introart_host.c, which renders the compositions on the host so the art
 * can be looked at without a 90-second load per iteration.
 */
#ifndef INTROART_H
#define INTROART_H

void iart_target(unsigned short *buf, int w, int h);
void iart_loading(void);
void iart_title(void);

#endif
