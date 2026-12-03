/*
 * Minimal reproduction of pjpipe's encoder spawn: fork, dup2 a pipe to stdin
 * and an anonymous temp file to stdout, exec "foo2xqx -F", feed one page,
 * then report the child's exit status and any stderr it produced.
 *
 * Build: mipsel-openwrt-linux-musl-gcc -O1 -o fragtest fragtest.c
 * Usage: ./fragtest <foo2xqx> <page.pbm>
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <foo2xqx> <page.pbm>\n", argv[0]);
		return 2;
	}
	const char *f2x = argv[1];

	FILE *in = fopen(argv[2], "rb");
	if (!in) {
		perror("open pbm");
		return 2;
	}
	/* Skip the PBM header the same way the splitter does. */
	int c;
	long w = 0, h = 0;
	if (getc(in) != 'P' || getc(in) != '4') {
		fprintf(stderr, "not P4\n");
		return 2;
	}
	for (;;) {
		c = getc(in);
		if (c == '#') {
			while ((c = getc(in)) != EOF && c != '\n') {
				;
			}
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			continue;
		}
		break;
	}
	ungetc(c, in);
	if (fscanf(in, "%ld %ld", &w, &h) != 2) {
		fprintf(stderr, "bad dims\n");
		return 2;
	}
	getc(in);                       /* single separator */
	long bytes = ((w + 7) / 8) * h;
	printf("page %ldx%ld -> %ld bytes of raster\n", w, h, bytes);

	char tmp[] = "/tmp/fragtest-XXXXXX";
	int frag = mkstemp(tmp);
	unlink(tmp);

	int fds[2];
	if (pipe(fds) != 0) {
		perror("pipe");
		return 1;
	}

	pid_t pid = fork();
	if (pid == 0) {
		dup2(fds[0], 0);
		dup2(frag, 1);
		/* stderr left alone on purpose: we want to see the complaint */
		execl(f2x, "foo2xqx", "-F", "-r600x600", (char *)NULL);
		perror("execl");
		_exit(127);
	}
	close(fds[0]);

	char *buf = malloc(65536);
	long left = bytes;
	while (left > 0) {
		size_t want = left > 65536 ? 65536 : (size_t)left;
		size_t got = fread(buf, 1, want, in);
		if (got != want) {
			printf("short read at %ld bytes left\n", left);
			break;
		}
		size_t off = 0;
		while (off < got) {
			ssize_t n = write(fds[1], buf + off, got - off);
			if (n < 0) {
				printf("write failed after %ld bytes: %s\n",
				       bytes - left, strerror(errno));
				left = -1;
				break;
			}
			off += (size_t)n;
		}
		if (left < 0) {
			break;
		}
		left -= (long)got;
	}
	close(fds[1]);

	int st = 0;
	waitpid(pid, &st, 0);
	printf("child exit: exited=%d status=%d\n",
	       WIFEXITED(st), WIFEXITED(st) ? WEXITSTATUS(st) : -1);

	if (lseek(frag, 0, SEEK_SET) == 0) {
		struct stat sb;
		fstat(frag, &sb);
		printf("fragment size: %lld bytes\n", (long long)sb.st_size);
	}
	return 0;
}
