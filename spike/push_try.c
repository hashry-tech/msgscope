/*
 * push_try: test helper for the fleet viewer. Can a plain C program on
 * the QNX target reach a machine on the network with one HTTP POST, using
 * nothing but sockets?
 *
 *   push_try <ip> <port>
 *
 * It prints the device's hostname, connects with a timeout, sends a small
 * POST, and prints the first line of the answer and how long each part took.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: push_try <ip> <port>\n"); return 2; }
    char host[128] = "?";
    gethostname(host, sizeof(host));
    printf("hostname: %s\n", host);

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)atoi(argv[2]));
    if (inet_pton(AF_INET, argv[1], &a.sin_addr) != 1) { fprintf(stderr, "bad address\n"); return 2; }

    double t0 = now_ms();
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == -1) { perror("socket"); return 1; }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);          /* connect with a timeout: 2 s */
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == -1 && errno != EINPROGRESS) { perror("connect"); return 1; }
    fd_set w; FD_ZERO(&w); FD_SET(s, &w);
    struct timeval tv = { 2, 0 };
    if (select(s + 1, NULL, &w, NULL, &tv) != 1) { printf("connect: timed out after %.0f ms\n", now_ms() - t0); return 1; }
    int e = 0; socklen_t el = sizeof(e);
    getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &el);
    if (e != 0) { printf("connect: %s after %.0f ms\n", strerror(e), now_ms() - t0); return 1; }
    printf("connected in %.1f ms\n", now_ms() - t0);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) & ~O_NONBLOCK);

    const char *body = "{\"v\":1,\"device\":\"push_try\"}\n{\"k\":\"sum\",\"client\":\"demo_client\",\"server\":\"demo_server\",\"n\":5}\n";
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "POST /ingest HTTP/1.1\r\nHost: %s:%s\r\nContent-Type: application/x-ndjson\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                     argv[1], argv[2], strlen(body), body);
    if (write(s, req, (size_t)n) != n) { perror("write"); return 1; }
    char ans[256];
    ssize_t got = read(s, ans, sizeof(ans) - 1);
    if (got <= 0) { printf("no answer (%s)\n", got == 0 ? "closed" : strerror(errno)); return 1; }
    ans[got] = '\0';
    char *nl = strchr(ans, '\r');
    if (nl) *nl = '\0';
    printf("answer: %s   (%.1f ms in all)\n", ans, now_ms() - t0);
    close(s);
    return 0;
}
