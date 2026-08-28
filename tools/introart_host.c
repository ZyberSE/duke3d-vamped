/*
 * introart_host.c -- render the intro's backgrounds on the host.
 *
 * The reason this exists: judging art on the Amiga costs a 90-second load per
 * look, which is a terrible loop for something as iterative as a background.
 * src/introart.c has no engine dependencies precisely so this can compile it
 * natively and dump a PPM in a second.
 *
 *   cc -O2 -o /tmp/iart tools/introart_host.c src/introart.c -Isrc
 *   /tmp/iart 640 360 out_prefix
 */
#include <stdio.h>
#include <stdlib.h>
#include "introart.h"

/*
 * Same scaling src/introui.c's frame_shade() does in its untapered middle
 * (channel *= keep/256, no blend target) -- reimplemented here rather than
 * linked, to keep this file's no-engine-deps promise. Lets the menu's actual
 * scrim value be judged against the real title art before ever touching the
 * Amiga.
 */
static void scrim(unsigned short *b, int w, int h, int keep)
{
	int i, n = w * h;
	for (i = 0; i < n; i++) {
		unsigned c = b[i];
		int r = (c >> 11) & 31, g = (c >> 5) & 63, bl = c & 31;
		r = (r * keep) >> 8; g = (g * keep) >> 8; bl = (bl * keep) >> 8;
		b[i] = (unsigned short)((r << 11) | (g << 5) | bl);
	}
}

static void dump(const char *path, const unsigned short *b, int w, int h)
{
	FILE *f = fopen(path, "wb");
	int i;

	if (!f) { perror(path); return; }
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	for (i = 0; i < w * h; i++) {
		unsigned c = b[i];
		int r = ((c >> 11) & 31), g = ((c >> 5) & 63), bl = (c & 31);
		fputc((r << 3) | (r >> 2), f);
		fputc((g << 2) | (g >> 4), f);
		fputc((bl << 3) | (bl >> 2), f);
	}
	fclose(f);
	printf("%s\n", path);
}

int main(int argc, char **argv)
{
	int w = argc > 1 ? atoi(argv[1]) : 640;
	int h = argc > 2 ? atoi(argv[2]) : 360;
	const char *pre = argc > 3 ? argv[3] : "iart";
	int menukeep = argc > 4 ? atoi(argv[4]) : 110;
	unsigned short *buf = malloc((size_t)w * h * 2);
	char path[256];

	if (!buf) return 1;
	iart_target(buf, w, h);

	iart_title();   snprintf(path, sizeof path, "%s_title.ppm", pre);   dump(path, buf, w, h);
	iart_loading(); snprintf(path, sizeof path, "%s_loading.ppm", pre); dump(path, buf, w, h);

	/*
	 * The menu (2026-08-27) is the title art again, under mnu_ground()'s
	 * frame_shade(0, xdim, 0, ydim, keep) scrim -- render that same
	 * composite here instead of a separate iart_menu(), which no longer
	 * exists. Pass a 5th arg to try a different keep than the shipped one.
	 */
	iart_title();
	scrim(buf, w, h, menukeep);
	snprintf(path, sizeof path, "%s_menu.ppm", pre); dump(path, buf, w, h);

	free(buf);
	return 0;
}
