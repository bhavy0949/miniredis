#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * client.c — a tiny interactive client for miniredis.
 *
 * It's the programmatic version of `nc 127.0.0.1 6379`: it opens a TCP
 * connection to the server, then loops reading commands from your keyboard,
 * sending each to the server, and printing the reply.
 *
 * The server side does socket() -> bind() -> listen() -> accept(); the CLIENT
 * side is simpler: socket() -> connect(). After that, both just read()/write().
 *
 * Connection close is handled on BOTH ends:
 *   - You close it   : Ctrl-D (EOF on stdin) or by typing `quit` / `exit`.
 *   - Server closes it: read() returns 0, or a write() fails with EPIPE.
 * In every case we close(fd) exactly once and exit cleanly.
 *
 * NOTE: miniredis is strictly request->response (it never pushes data on its
 * own), so a simple "send one command, then read one reply" loop is correct.
 * If the server could push unsolicited messages, we'd have to select()/poll()
 * on stdin and the socket together.
 *
 * Build:  cc -Wall -Wextra -O2 -std=c11 -o client client.c
 * Run:    ./client                 (defaults to 127.0.0.1:6379)
 *         ./client 127.0.0.1 6379  (host and port are optional args)
 */

#define DEFAULT_HOST "127.0.0.1"
#define DEFAULT_PORT 6379
#define LINE_MAX 4096

/* Write the whole buffer, retrying on partial writes / EINTR.
 * Returns 0 on success, -1 if the connection is gone (e.g. server closed). */
static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue; /* interrupted — retry */
            return -1;                    /* EPIPE etc: server is gone */
        }
        off += (size_t)n;
    }
    return 0;
}

/* Read and print the server's reply. miniredis answers one line per command,
 * so we read until we've seen a newline. Returns 0 normally, or -1 if the
 * server closed the connection (read == 0) or errored. */
static int read_reply(int fd) {
    char buf[LINE_MAX];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n == 0) return -1;                 /* server closed the connection */
        if (n < 0) {
            if (errno == EINTR) continue;      /* interrupted — retry */
            perror("read");
            return -1;
        }
        buf[n] = '\0';
        fputs(buf, stdout);                    /* echo the reply to the screen */
        if (memchr(buf, '\n', (size_t)n))      /* got a full line -> done */
            return 0;
    }
}

int main(int argc, char **argv) {
    const char *host = (argc > 1) ? argv[1] : DEFAULT_HOST;
    int         port = (argc > 2) ? atoi(argv[2]) : DEFAULT_PORT;

    /* If we write to a socket the server already closed, the kernel raises
     * SIGPIPE, which would kill us. Ignore it and handle the write error. */
    signal(SIGPIPE, SIG_IGN);

    /* 1. Create the socket (TCP over IPv4). */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    /* 2. Fill in the server's address. */
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        fprintf(stderr, "invalid host address: %s\n", host);
        close(fd);
        return 1;
    }

    /* 3. connect() — this is the client-side handshake (vs bind/listen/accept
     *    on the server). On success we have a live connection. */
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        close(fd);
        return 1;
    }
    printf("connected to %s:%d — type commands, Ctrl-D or `quit` to exit\n",
           host, port);

    /* 4. The request/response loop. fgets returns NULL on EOF (Ctrl-D). */
    char line[LINE_MAX];
    while (fgets(line, sizeof(line), stdin) != NULL) {
        /* Let the user close the connection locally. */
        if (strcmp(line, "quit\n") == 0 || strcmp(line, "exit\n") == 0)
            break;

        /* Skip blank lines: the server sends no reply to an empty command,
         * so sending one would make read_reply() block forever. */
        if (line[strspn(line, " \t\r\n")] == '\0')
            continue;

        /* fgets keeps the trailing '\n', which is exactly the delimiter the
         * server uses to frame a command — so we can send the line as-is. */
        if (write_all(fd, line, strlen(line)) < 0) {
            fprintf(stderr, "server closed the connection\n");
            break;
        }
        if (read_reply(fd) < 0) {
            fprintf(stderr, "server closed the connection\n");
            break;
        }
    }

    /* 5. Clean shutdown — close the connection exactly once, on every exit
     *    path (Ctrl-D, `quit`, or the server hanging up). */
    printf("closing connection\n");
    close(fd);
    return 0;
}
