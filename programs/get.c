// get.c - Download something with HTTP
//
// get URL: show it. get URL FILE: save it.
// Only http://. For https:// there is no encryption here yet.

#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_HEAD 16384

static char buf[65536];

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int connect_to(const char *host, const char *port) {
    struct addrinfo want = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *found;
    int error = getaddrinfo(host, port, &want, &found);
    if (error) {
        fprintf(stderr, "get: %s: %s\n", host, gai_strerror(error));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *a = found; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
            error = errno;
            close(fd);
            errno = error;
            fd = -1;
        }
    }
    if (fd < 0) fprintf(stderr, "get: %s: %s\n", host, strerror(errno));
    freeaddrinfo(found);
    return fd;
}

// Finds a line of the head, such as "Location: ...", and ends it with a 0
static char *head_line(char *head, const char *name) {
    size_t length = strlen(name);
    for (char *line = head; (line = strchr(line, '\n')) != NULL; ) {
        line++;
        if (strncasecmp(line, name, length) != 0 || line[length] != ':') continue;
        line += length + 1;
        line += strspn(line, " \t");
        return strndup(line, strcspn(line, "\r\n"));
    }
    return NULL;
}

// Returns 0 if it went well, 1 if not, and 2 if it has moved to what is in url now
static int get(char *url, size_t url_size, const char *file) {
    char host[256];
    if (strncasecmp(url, "https:", 6) == 0) {
        fprintf(stderr, "get: %s: https needs encryption, which isn't there yet\n", url);
        return 1;
    }
    char *start = strncasecmp(url, "http://", 7) == 0 ? url + 7 : url;
    size_t length = strcspn(start, "/?#");
    if (length == 0 || length >= sizeof(host) || strstr(start, "://") == start + length - 1) {
        fprintf(stderr, "get: %s isn't an address like http://example.com/page\n", url);
        return 1;
    }
    memcpy(host, start, length);
    host[length] = '\0';
    char *path = start + length;
    path[strcspn(path, "#")] = '\0';
    char name[256];
    strcpy(name, host);
    char *port = strchr(name, ':');
    if (port) *port++ = '\0';

    int fd = connect_to(name, port && *port ? port : "80");
    if (fd < 0) return 1;
    // Version 1.0, so that the answer comes in one piece and then the connection ends
    int size = snprintf(buf, sizeof(buf), "GET %s%s HTTP/1.0\r\nHost: %s\r\nUser-Agent: get\r\nAccept: */*\r\n\r\n",
                        *path == '/' ? "" : "/", path, host);
    for (int done = 0; done < size; ) {
        ssize_t n = send(fd, buf + done, size - done, MSG_NOSIGNAL);
        if (n < 0) {
            perror("get: sending");
            close(fd);
            return 1;
        }
        done += n;
    }

    // The head, up to the first empty line
    size_t used = 0;
    char *body = NULL;
    while (!body && used < MAX_HEAD) {
        ssize_t n = recv(fd, buf + used, MAX_HEAD - used, 0);
        if (n <= 0) {
            fprintf(stderr, "get: %s: %s\n", host, n < 0 ? strerror(errno) : "no answer that makes sense");
            close(fd);
            return 1;
        }
        used += n;
        buf[used] = '\0';
        body = strstr(buf, "\r\n\r\n");
        if (body) body += 4;
        else if ((body = strstr(buf, "\n\n")) != NULL) body += 2;
    }
    int status = 0;
    if (!body || sscanf(buf, "HTTP/%*d.%*d %d", &status) != 1) {
        fprintf(stderr, "get: %s: that isn't HTTP\n", host);
        close(fd);
        return 1;
    }
    char end = body[-1];
    body[-1] = '\0';            // For head_line()
    char *location = head_line(buf, "Location"), *length_text = head_line(buf, "Content-Length");
    if (status >= 300 && status < 400 && location) {
        close(fd);
        if (*location == '/' && location[1] != '/') snprintf(url, url_size, "http://%s%s", host, location);
        else if (*location == '/') snprintf(url, url_size, "http:%s", location);
        else snprintf(url, url_size, "%s", location);
        free(location);
        free(length_text);
        return 2;
    }
    if (status >= 400) fprintf(stderr, "get: %.*s\n", (int)strcspn(buf, "\r\n"), buf);
    body[-1] = end;
    long expected = length_text ? atol(length_text) : -1;
    free(location);
    free(length_text);

    int result = status >= 400;
    FILE *out = file && !result ? fopen(file, "w") : stdout;
    if (!out) {
        fprintf(stderr, "get: %s: %s\n", file, strerror(errno));
        close(fd);
        return 1;
    }
    long total = 0;
    double began = now(), told = began;
    int progress = out != stdout && isatty(2);
    ssize_t n = buf + used - body;
    memmove(buf, body, n);
    while (1) {
        if (n > 0 && fwrite(buf, 1, n, out) != (size_t)n) break;
        total += n;
        if (expected >= 0 && total >= expected) break;
        if (progress && now() - told > 0.5) {
            told = now();
            fprintf(stderr, "\r%ld KB%s", total / 1024, "   ");
        }
        n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
    }
    if (n < 0) fprintf(stderr, "get: %s: %s\n", host, strerror(errno));
    int failed = ferror(out) || (out == stdout ? fflush(out) : fclose(out)) != 0;
    if (failed) fprintf(stderr, "get: %s: %s\n", out == stdout ? "output" : file, strerror(errno));
    if (n >= 0 && !failed && expected > total)
        fprintf(stderr, "get: it ended after %ld of %ld bytes\n", total, expected);
    if (n < 0 || failed || expected > total) result = 1;
    double time = now() - began;
    if (out != stdout && !result)
        fprintf(stderr, "%s%ld bytes in %.1f s\n", progress ? "\r" : "", total, time);
    close(fd);
    return result;
}

int main(int argc, char *argv[]) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: get URL [FILE]\n");
        return 2;
    }
    static char url[4096];
    snprintf(url, sizeof(url), "%s", argv[1]);
    for (int i = 0; i < 10; i++) {
        int result = get(url, sizeof(url), argc > 2 ? argv[2] : NULL);
        if (result != 2) return result;
    }
    fprintf(stderr, "get: it was sent on to another address too often\n");
    return 1;
}
