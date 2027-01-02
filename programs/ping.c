// ping.c - Ask another computer for an answer, and measure how long it takes
//
// ping [-c COUNT] [-i SECONDS] [-s SIZE] HOST

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_SIZE 65000

static volatile sig_atomic_t stop;
static unsigned char out[8 + MAX_SIZE], in[8 + MAX_SIZE];

static void on_ctrl_c(int signal) { stop = 1; }

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int usage(void) {
    fprintf(stderr, "Usage: ping [-c COUNT] [-i SECONDS] [-s SIZE] HOST\n");
    return 2;
}

int main(int argc, char *argv[]) {
    long count = 0, size = 56;
    double interval = 1000;
    int option;
    while ((option = getopt(argc, argv, "c:i:s:")) != -1) {
        if (option == 'c') count = atol(optarg);
        else if (option == 'i') interval = atof(optarg) * 1000;
        else if (option == 's') size = atol(optarg);
        else return usage();
    }
    if (optind != argc - 1 || count < 0 || interval < 0 || size < 0 || size > MAX_SIZE) return usage();
    const char *host = argv[optind];

    struct addrinfo want = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *found;
    int error = getaddrinfo(host, NULL, &want, &found);
    if (error) {
        fprintf(stderr, "ping: %s: %s\n", host, gai_strerror(error));
        return 2;
    }
    struct sockaddr_in to = *(struct sockaddr_in *)found->ai_addr;
    freeaddrinfo(found);
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (fd < 0) {
        perror("ping");
        return 2;
    }
    struct sigaction action = { .sa_handler = on_ctrl_c };
    sigaction(SIGINT, &action, NULL);
    printf("%s is %s. Ctrl+C ends this.\n", host, inet_ntoa(to.sin_addr));

    // Every open ping socket gets all answers, so the id says which are for us
    struct icmphdr head = { .type = ICMP_ECHO, .un.echo.id = htons(getpid()) };
    for (long i = 0; i < size; i++) out[8 + i] = i;
    double first = now(), least = 1e9, most = 0, total = 0;
    long sent = 0, received = 0;
    while (!stop && (!count || sent < count)) {
        double start = now();
        head.un.echo.sequence = htons(++sent);
        memcpy(out, &head, 8);
        if (sendto(fd, out, 8 + size, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
            if (errno == EINTR) break;
            printf("Number %ld: %s\n", sent, strerror(errno));
        }
        // Answers, until it is time for the next one. After the last, wait 2 seconds at most.
        int last = count && sent == count;
        double until = start + (last ? 2000 : interval), left;
        while (!stop && !(last && received >= sent) && (left = until - now()) > 0) {
            struct pollfd wait = { .fd = fd, .events = POLLIN };
            if (poll(&wait, 1, left + 1) <= 0) continue;
            struct sockaddr_in from;
            socklen_t from_size = sizeof(from);
            ssize_t n = recvfrom(fd, in, sizeof(in), MSG_DONTWAIT, (struct sockaddr *)&from, &from_size);
            struct icmphdr got;
            if (n < 8) continue;
            memcpy(&got, in, 8);
            if (got.type == ICMP_DEST_UNREACH || got.type == ICMP_TIME_EXCEEDED) {
                // It contains the start of the packet that it is about: 20 bytes IP, then ours
                if (n < 36 || memcmp(in + 8 + 20 + 4, &head.un.echo.id, 2) != 0) continue;
                printf("%s says: %s\n", inet_ntoa(from.sin_addr),
                       got.type == ICMP_TIME_EXCEEDED ? "it took too many steps" : "it can't be reached");
                continue;
            }
            if (got.type != ICMP_ECHOREPLY || got.un.echo.id != head.un.echo.id) continue;
            unsigned short number = ntohs(got.un.echo.sequence);
            if (number != (unsigned short)sent) {
                printf("Number %u came too late\n", number);
                received++;
                continue;
            }
            double time = now() - start;
            received++;
            total += time;
            if (time < least) least = time;
            if (time > most) most = time;
            printf("%zd bytes from %s, number %u: %.2f ms%s\n", n, inet_ntoa(from.sin_addr), number, time,
                   n == 8 + size && memcmp(in + 8, out + 8, size) == 0 ? "" : ", but not what was sent");
        }
    }
    printf("%ld sent, %ld answered", sent, received);
    if (most > 0) printf(", %.2f to %.2f ms, %.2f on average", least, most, total / received);
    printf(", in %.1f s\n", (now() - first) / 1000);
    return received == 0;
}
