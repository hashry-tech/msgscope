/*
 * fifo_meter: day-one test helper. Reads a FIFO (or file) and prints how many
 * bytes arrived in each second, to show whether a stream is live.
 *
 *   fifo_meter <path> <seconds> [save-file|-] [delay-ms-per-read]
 *
 * save-file          also write every byte read to this file
 * delay-ms-per-read  sleep after each read, to act as a slow reader
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: fifo_meter <path> <seconds> [save-file|-] [delay-ms-per-read]\n");
        return 2;
    }
    const char *path  = argv[1];
    double      limit = atof(argv[2]);
    const char *save  = (argc > 3 && strcmp(argv[3], "-") != 0) ? argv[3] : NULL;
    long        delay = argc > 4 ? atol(argv[4]) : 0;

    double t0 = now_s();
    int fd = strcmp(path, "-") == 0 ? 0 : open(path, O_RDONLY);   /* "-" reads standard input */
    if (fd == -1) { perror("fifo_meter: open"); return 1; }
    printf("open returned after %.0f ms\n", (now_s() - t0) * 1000);

    FILE *out = save ? fopen(save, "wb") : NULL;
    static char buf[65536];
    long long total = 0, in_bucket = 0;
    int reads_in_bucket = 0, bucket = 0;
    double t_open = now_s();

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        double  el = now_s() - t_open;
        int     b = (int)el;
        while (bucket < b) {
            printf("second %d: %lld bytes in %d reads\n", bucket + 1, in_bucket, reads_in_bucket);
            in_bucket = 0; reads_in_bucket = 0; bucket++;
        }
        if (n == 0) { printf("end of stream after %.2f s\n", el); break; }
        if (n < 0)  { if (errno == EINTR) continue; perror("fifo_meter: read"); break; }
        total += n; in_bucket += n; reads_in_bucket++;
        if (out) fwrite(buf, 1, (size_t)n, out);
        if (el >= limit) break;
        if (delay > 0) usleep((useconds_t)delay * 1000);
    }
    printf("second %d: %lld bytes in %d reads\n", bucket + 1, in_bucket, reads_in_bucket);
    printf("total %lld bytes\n", total);
    fflush(stdout);
    if (out) fclose(out);
    close(fd);
    return 0;
}
