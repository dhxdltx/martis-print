/* Minimal driver for pjpipe_run(): renders one file into another file.
 * Used to reproduce/benchmark the pipeline on a normal Linux box.
 *
 *   ./pptest <gs> <foo2xqx> <in.ps|pdf> <out.xqx> [workers] [res]
 */
#include "pjpipe.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 5) {
		fprintf(stderr, "usage: %s <gs> <foo2xqx> <in> <out> [workers] [res]\n",
		        argv[0]);
		return 2;
	}
	int src = open(argv[3], O_RDONLY);
	int dev = open(argv[4], O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (src < 0 || dev < 0) {
		perror("open");
		return 1;
	}

	pjpipe_cfg_t cfg = {
		.gs      = argv[1],
		.foo2xqx = argv[2],
		.res     = (argc > 6) ? argv[6] : "600x600",
		.paper   = "A4",
		.src_fd  = src,
		.dev_fd  = dev,
		.workers = (argc > 5) ? atoi(argv[5]) : 2,
		.window  = 0,
	};

	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);

	char err[192] = "";
	int rc = pjpipe_run(&cfg, err, sizeof(err));

	clock_gettime(CLOCK_MONOTONIC, &t1);
	double dt = (double)(t1.tv_sec - t0.tv_sec) +
	            (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
	printf("rc=%d %.3f s workers=%d mem=%ld MB err=%s\n",
	       rc, dt, cfg.workers, (long)(cfg.workers * 4), err);
	return rc == 0 ? 0 : 1;
}
