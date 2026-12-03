/* Prints what the auto-scaler decides, so the worker count can be checked on
 * any box without running a print job. */
#include <stdio.h>
#include "pjpipe.h"

int main(int argc, char **argv)
{
	const char *res = (argc > 1) ? argv[1] : "600x600";
	printf("physical cores: %d\n", pjpipe_cores());
	printf("%s: auto=%d  -T1=%d  -T2=%d  -T4=%d  -T8=%d\n", res,
	       pjpipe_workers(0, res), pjpipe_workers(1, res),
	       pjpipe_workers(2, res), pjpipe_workers(4, res),
	       pjpipe_workers(8, res));
	return 0;
}
