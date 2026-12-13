/* vi: set sw=4 ts=4: */
/*
 * Mini fastfetch implementation for busybox
 *
 * Shows the machine and the running kernel the way the old brsh builtin did,
 * now as an ordinary BusyBox applet so /bin/sh can run it.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA
 */

/* getopt not needed */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include "busybox.h"

static const char *roo_art[] = {
"      /\\       /\\      ",
"     |  \\_____/  |     ",
"     |   o   o   |     ",
"      \\    ^    /      ",
"       \\  '-'  /       ",
"        )     (        ",
"       /       \\       ",
"      |  .---.  |      ",
"      |  | o |  |      ",
"      |  '---'  |      ",
"       \\       / \\     ",
"        |     |   '--. ",
"       _|     |_     '.",
"      (___) (___)______)",
	0
};

/*
 * struct sysinfo counts memory in units of mem_unit bytes.  Kernels before
 * 2.4 could leave mem_unit at zero, and this port has reported both
 * "bytes, unit 1" and "pages, unit PAGE_SIZE" over its life, so reduce to
 * kilobytes without assuming either.
 */
static unsigned long kb(unsigned long value, unsigned long unit)
{
	if (unit == 0)
		unit = 1;
	if (unit >= 1024)
		return value * (unit / 1024);
	return value / (1024 / unit);
}

static void show_size(unsigned long kilobytes)
{
	if (kilobytes >= 1024)
		printf("%lu.%lu MB", kilobytes / 1024,
		       (kilobytes % 1024) * 10 / 1024);
	else
		printf("%lu KB", kilobytes);
}

extern int fastfetch_main(int argc, char **argv)
{
	struct utsname uts;
	struct sysinfo si;
	unsigned long total, freemem;
	long up;
	int line = 0;

	if (argc > 1 && **(argv + 1) == '-')
		show_usage();

	memset(&uts, 0, sizeof(uts));
	memset(&si, 0, sizeof(si));
	uname(&uts);
	sysinfo(&si);

	total = kb(si.totalram, si.mem_unit);
	freemem = kb(si.freeram, si.mem_unit);
	up = si.uptime;

	printf("\n");
	while (roo_art[line]) {
		printf("%s  ", roo_art[line]);

		switch (line) {
		case 0:
			printf("Blackroo Linux");
			break;
		case 1:
			printf("--------------");
			break;
		case 2:
			printf("host    %s", uts.nodename[0] ? uts.nodename : "c27i");
			break;
		case 3:
			printf("kernel  %s %s", uts.sysname[0] ? uts.sysname : "Linux",
			       uts.release);
			break;
		case 4:
			printf("arch    %s (MIPS-I, no MMU)",
			       uts.machine[0] ? uts.machine : "mipsnommu");
			break;
		case 5:
			printf("uptime  ");
			if (up >= 3600)
				printf("%ldh ", up / 3600);
			if (up >= 60)
				printf("%ldm ", (up % 3600) / 60);
			printf("%lds", up % 60);
			break;
		case 6:
			printf("memory  ");
			if (freemem <= total)
				show_size(total - freemem);
			else
				show_size(total);
			printf(" used of ");
			show_size(total);
			break;
		case 7:
			printf("free    ");
			show_size(freemem);
			break;
		case 8:
			printf("procs   %u", si.procs);
			break;
		case 9:
			printf("shell   BusyBox 0.60.5 hush");
			break;
		case 10:
			printf("display 128x160 LCD + keypad");
			break;
		case 11:
			printf("root    ramdisk (ext2, RAM only)");
			break;
		case 12:
			printf("link    PC link (ROM monitor)");
			break;
		case 13:
			printf("Blackroo 2022-2026");
			break;
		default:
			break;
		}

		printf("\n");
		line++;
	}
	printf("\n");

	return EXIT_SUCCESS;
}
