// libctest.c - Tests the C library and the system calls under it
//
// libctest: everything that needs no keyboard. Also on the SD card, if there is one.
// libctest keys: read keys without Enter, until q
// libctest ctrlc: a handler for Ctrl+C
// libctest network: only that part

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>

static int checks, failures;

#define CHECK(what) do { \
        checks++; \
        errno = 0; \
        if (!(what)) { \
            failures++; \
            printf("  line %d: %s (errno: %s)\n", __LINE__, #what, strerror(errno)); \
        } \
    } while (0)

#define FAILS(call, error) CHECK((call) == -1 && errno == (error))

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fputs(text, f) >= 0);
    CHECK(fclose(f) == 0);
}

static int file_is(const char *path, const char *text) {
    char buf[256] = "";
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    return n == strlen(text) && memcmp(buf, text, n) == 0;
}

// ---- Text, numbers and memory ----

static _Thread_local int thread_local_number = 42;
static int constructed;
static void __attribute__((constructor)) before_main(void) { constructed = 1; }

static int compare(const void *a, const void *b) {
    return *(const int *)a - *(const int *)b;
}

static void test_language(void) {
    char buf[200];
    CHECK(constructed == 1);
    CHECK(thread_local_number == 42);

    snprintf(buf, sizeof(buf), "%5d|%-5s|%05.1f|%x|%g|%e|%Lf|%s", 42, "ab", 3.14159, 255, 1e20, 12345.678,
             1.5L, "end");
    CHECK(strcmp(buf, "   42|ab   |003.1|ff|1e+20|1.234568e+04|1.500000|end") == 0);
    int a;
    double d;
    char word[20];
    CHECK(sscanf("12 3.5e2 word", "%d %lf %19s", &a, &d, word) == 3);
    CHECK(a == 12 && d == 350 && strcmp(word, "word") == 0);
    CHECK(strtod("0.1", NULL) == 0.1);
    CHECK(strtol("-0x1F", NULL, 0) == -31);
    CHECK(strtoul("99999999999999999999", NULL, 10) == ULONG_MAX && errno == ERANGE);

    CHECK(fabs(pow(2, 0.5) - sqrt(2)) < 1e-15);
    CHECK(fabs(atan2(1, 1) * 4 - M_PI) < 1e-15);
    CHECK(fabs(tgamma(5) - 24) < 1e-12);
    CHECK(powl(2, 100) == 1267650600228229401496703205376.0L);
    CHECK(isnan(NAN) && isinf(HUGE_VAL) && fmod(7, 4) == 3);

    int numbers[1000];
    srand(1);
    for (int i = 0; i < 1000; i++) numbers[i] = rand() % 10000;
    qsort(numbers, 1000, sizeof(int), compare);
    int sorted = 1;
    for (int i = 1; i < 1000; i++) sorted &= numbers[i - 1] <= numbers[i];
    CHECK(sorted);

    regex_t regex;
    regmatch_t match[2];
    CHECK(regcomp(&regex, "([a-z]+)[0-9]{2}$", REG_EXTENDED) == 0);
    CHECK(regexec(&regex, "12 abc34", 2, match, 0) == 0 && match[1].rm_so == 3 && match[1].rm_eo == 6);
    CHECK(regexec(&regex, "12 abc3", 2, match, 0) == REG_NOMATCH);
    regfree(&regex);

    CHECK(setlocale(LC_ALL, "") != NULL);
    wchar_t wide[10];
    CHECK(mbstowcs(wide, "h\xc3\xa9!", 10) == 3 && wide[1] == 0xE9);

    jmp_buf env;
    volatile int jumps = 0;
    if (setjmp(env) < 3) longjmp(env, ++jumps);
    CHECK(jumps == 3);
}

static void test_memory(void) {
    static unsigned char *blocks[500];
    static size_t sizes[500];
    int wrong = 0;
    srand(7);
    for (int i = 0; i < 20000; i++) {
        int n = rand() % 500;
        if (blocks[n]) {
            for (size_t j = 0; j < sizes[n]; j += 97) wrong += blocks[n][j] != (unsigned char)n;
            if (rand() % 3 == 0) {
                free(blocks[n]);
                blocks[n] = NULL;
                continue;
            }
        }
        size_t size = rand() % 20 ? rand() % 2000 : rand() % 300000;
        size_t keep = size < sizes[n] ? size : sizes[n];
        unsigned char *p = realloc(blocks[n], size + 1);
        if (!p) {
            wrong++;
            continue;
        }
        if (blocks[n]) for (size_t j = 0; j < keep; j += 97) wrong += p[j] != (unsigned char)n;
        memset(p, n, size);
        blocks[n] = p;
        sizes[n] = size;
    }
    CHECK(wrong == 0);
    for (int i = 0; i < 500; i++) free(blocks[i]);

    char *big = malloc(100 << 20);
    CHECK(big != NULL);
    if (big) big[(100 << 20) - 1] = 1;
    free(big);
    void *volatile too_big;     // volatile, or GCC leaves it out, because surely it works
    CHECK((too_big = malloc(1UL << 40)) == NULL && errno == ENOMEM);
    CHECK((unsigned long)aligned_alloc(4096, 8192) % 4096 == 0);

    char *map = mmap(NULL, 5 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(map != MAP_FAILED);
    map[0] = map[5 * 4096 - 1] = 1;
    CHECK(munmap(map + 4096, 4096) == 0);
    CHECK(map[0] == 1 && map[5 * 4096 - 1] == 1);
    CHECK(munmap(map, 5 * 4096) == 0);
    FAILS(munmap((void *)0x1000, 4096), EINVAL);

    pthread_attr_t attr;
    size_t size;
    void *start;
    CHECK(pthread_getattr_np(pthread_self(), &attr) == 0);
    CHECK(pthread_attr_getstack(&attr, &start, &size) == 0);
    CHECK(size > 900000 && size <= 1 << 20 && (char *)&size > (char *)start);
    char on_stack[800000];
    memset(on_stack, 1, sizeof(on_stack));
    CHECK(((volatile char *)on_stack)[5] == 1);
}

// ---- Files ----

static void test_files(const char *folder) {
    struct stat info, other;
    char buf[200];
    printf("Files in %s\n", folder);
    CHECK(chdir(folder) == 0);
    if (mkdir("libctest", 0777) != 0) {
        printf("  Can't make the folder %s/libctest: %s\n", folder, strerror(errno));
        failures++;
        return;
    }
    CHECK(chdir("libctest/") == 0);
    snprintf(buf, sizeof(buf), "%s/libctest", folder);
    char *here = getcwd(NULL, 0);
    CHECK(here && strcmp(here, buf) == 0);
    free(here);
    CHECK(getcwd(buf, 3) == NULL && errno == ERANGE);

    time_t before = time(NULL);
    write_file("a.txt", "Hello\nworld\n");
    CHECK(stat("a.txt", &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 12);
    CHECK(info.st_mtime >= before - 2 && info.st_mtime <= time(NULL) + 2);
    CHECK(stat(".", &info) == 0 && S_ISDIR(info.st_mode));
    FAILS(stat("b.txt", &info), ENOENT);
    FAILS(stat("a.txt/", &info), ENOTDIR);
    FAILS(open("a.txt", O_RDWR | O_CREAT | O_EXCL, 0666), EEXIST);
    FAILS(mkdir("a.txt", 0777), EEXIST);
    FAILS(open(".", O_WRONLY), EISDIR);

    // Seeking, and reading and writing in one file
    FILE *f = fopen("a.txt", "r+");
    CHECK(f != NULL);
    CHECK(fseek(f, 6, SEEK_SET) == 0 && fgets(buf, sizeof(buf), f) && strcmp(buf, "world\n") == 0);
    CHECK(fseek(f, -6, SEEK_END) == 0 && fputs("W", f) >= 0);
    rewind(f);
    CHECK(fread(buf, 1, 12, f) == 12 && memcmp(buf, "Hello\nWorld\n", 12) == 0);
    CHECK(ftell(f) == 12 && fgetc(f) == EOF && feof(f));
    fclose(f);

    int fd = open("a.txt", O_RDWR);
    CHECK(fd >= 3);
    CHECK(pread(fd, buf, 5, 6) == 5 && memcmp(buf, "World", 5) == 0);
    CHECK(lseek(fd, 0, SEEK_CUR) == 0);
    CHECK(ftruncate(fd, 5) == 0 && file_is("a.txt", "Hello"));
    CHECK(pwrite(fd, "!", 1, 7) == 1);
    CHECK(read(fd, buf, sizeof(buf)) == 8 && memcmp(buf, "Hello\0\0!", 8) == 0);
    FAILS(lseek(fd, -1, SEEK_SET), EINVAL);
    int copy = dup(fd);
    CHECK(copy > fd && lseek(fd, 2, SEEK_SET) == 2 && lseek(copy, 0, SEEK_CUR) == 2);
    CHECK((fcntl(copy, F_GETFL) & O_ACCMODE) == O_RDWR);
    CHECK(close(fd) == 0 && read(copy, buf, 3) == 3 && memcmp(buf, "llo", 3) == 0);
    CHECK(fstat(copy, &info) == 0 && stat("a.txt", &other) == 0 && info.st_ino == other.st_ino &&
          info.st_dev == other.st_dev);
    CHECK(close(copy) == 0);
    FAILS(close(copy), EBADF);

    // A file that is read and emptied at the same time, which the kernel's own flag refuses
    write_file("a.txt", "one");
    f = fopen("a.txt", "r");
    write_file("a.txt", "two");
    CHECK(f && fgetc(f) == 't');
    if (f) fclose(f);

    f = fopen("a.txt", "a");
    CHECK(f && fputs(" three", f) >= 0 && fclose(f) == 0 && file_is("a.txt", "two three"));

    char *map = MAP_FAILED;
    fd = open("a.txt", O_RDONLY);
    CHECK((map = mmap(NULL, 9, PROT_READ, MAP_PRIVATE, fd, 0)) != MAP_FAILED);
    CHECK(memcmp(map, "two three\0", 10) == 0 && munmap(map, 9) == 0);
    close(fd);

    // Names
    char name[256];
    memset(name, 'n', 255);
    name[255] = '\0';
    write_file(name, "long");
    CHECK(file_is(name, "long") && unlink(name) == 0);
    write_file("old", "old");
    CHECK(rename("old", "a.txt") == 0 && file_is("a.txt", "old") && access("old", F_OK) == -1);
    CHECK(mkdir("folder", 0777) == 0 && mkdir("empty", 0777) == 0);
    CHECK(rename("a.txt", "folder/b.txt") == 0 && file_is("folder/b.txt", "old"));
    FAILS(rename("folder", "folder/x"), EINVAL);
    FAILS(rename("empty", "folder"), ENOTEMPTY);
    FAILS(rename("folder/b.txt", "empty"), EISDIR);
    CHECK(rename("folder", "empty") == 0 && file_is("empty/b.txt", "old"));
    FAILS(rmdir("empty"), ENOTEMPTY);
    FAILS(unlink("empty"), EISDIR);

    struct utimbuf times = { 1000000000, 1000000000 };
    CHECK(utime("empty/b.txt", &times) == 0 && stat("empty/b.txt", &info) == 0);
    CHECK(info.st_mtime == 1000000000);

    // A file that is deleted or replaced while it is open
    write_file("x", "first");
    fd = open("x", O_RDONLY);
    write_file("y", "second");
    CHECK(rename("y", "x") == 0 && read(fd, buf, 10) == 5 && memcmp(buf, "first", 5) == 0);
    CHECK(file_is("x", "second"));
    close(fd);

    // Folders
    for (int i = 0; i < 40; i++) {
        snprintf(buf, sizeof(buf), "empty/file number %d with a name", i);
        write_file(buf, "");
    }
    glob_t found;
    CHECK(glob("empty/*1*with*", 0, NULL, &found) == 0 && found.gl_pathc == 13);
    globfree(&found);
    DIR *dir = opendir("empty");
    struct dirent *entry;
    int count = 0;
    CHECK(dir != NULL);
    while (dir && (entry = readdir(dir))) {
        if (entry->d_name[0] == '.') continue;
        count++;
        CHECK(unlinkat(dirfd(dir), entry->d_name, 0) == 0);     // While going through it
    }
    CHECK(count == 41);
    if (dir) closedir(dir);

    CHECK(rmdir("empty") == 0 && unlink("x") == 0);
    CHECK(chdir("..") == 0 && rmdir("libctest") == 0);
}

static void test_big_file(void) {
    static char block[65536], back[65536];
    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (!f) return;
    for (int i = 0; i < 65536; i++) block[i] = i * 7;
    int wrong = 0;
    for (int i = 0; i < 48; i++) wrong += fwrite(block, 1, sizeof(block), f) != sizeof(block);
    rewind(f);
    for (int i = 0; i < 48; i++)
        wrong += fread(back, 1, sizeof(back), f) != sizeof(back) || memcmp(block, back, sizeof(back));
    CHECK(wrong == 0);
    fclose(f);
}

// ---- Programs, time and signals ----

static void test_programs(void) {
    char buf[200];
    fflush(stdout);
    CHECK(system("true_or_not 2> /dev/null") != 0);
    CHECK(system("echo from the shell > /tmp/libctest.out") == 0);
    CHECK(file_is("/tmp/libctest.out", "from the shell\n"));
    CHECK(WEXITSTATUS(system("grep nothing /tmp/libctest.out > /dev/null")) == 1);
    unlink("/tmp/libctest.out");

    FILE *p = popen("echo one two | wc", "r");
    int lines = 0, words = 0;
    CHECK(p && fscanf(p, "%d%*[^0-9]%d", &lines, &words) == 2 && lines == 1 && words == 2);
    if (p) CHECK(pclose(p) == 0);
    p = popen("cat > /tmp/libctest.out", "w");
    CHECK(p && fputs("into it", p) >= 0 && pclose(p) == 0 && file_is("/tmp/libctest.out", "into it"));
    unlink("/tmp/libctest.out");

    pid_t id;
    int status;
    CHECK(posix_spawnp(&id, "spin", NULL, NULL, (char *[]){ "spin", NULL }, environ) == 0);
    CHECK(waitpid(id, &status, WNOHANG) == 0);
    CHECK(kill(id, SIGTERM) == 0 && waitpid(id, &status, 0) == id && WIFSIGNALED(status));
    setenv("LIBCTEST", "with  two spaces", 1);
    CHECK(system("echo $? > /dev/null; libctest environment") == 0);
    unsetenv("LIBCTEST");
    CHECK(system("libctest environment") != 0);
    CHECK(posix_spawn(&id, "/bin/libctest", NULL, NULL, (char *[]){ "libctest", "environment", NULL },
        (char *[]){ "LIBCTEST=with  two spaces", NULL }) == 0);
    CHECK(waitpid(id, &status, 0) == id && status == 0);
    CHECK(posix_spawn(&id, "/bin/nope", NULL, NULL, (char *[]){ "nope", NULL }, environ) == ENOENT);
    CHECK(posix_spawn(&id, "/bin/fault", NULL, NULL, (char *[]){ "fault", NULL }, environ) == 0);
    CHECK(waitpid(id, &status, 0) == id && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    FAILS(waitpid(-1, &status, 0), ECHILD);
    FAILS(fork(), ENOSYS);

    // A shell's way to send the output of some calls to a file, and then back
    fflush(stdout);
    int saved = dup(1), fd = open("/tmp/libctest.out", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    dup2(fd, 1);
    printf("captured");
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    close(fd);
    CHECK(file_is("/tmp/libctest.out", "captured") && isatty(1) == isatty(2));

    // The lowest number is free, so the next file gets it
    saved = dup(0);
    CHECK(close(0) == 0);
    FAILS(read(0, buf, 1), EBADF);
    CHECK(open("/tmp/libctest.out", O_RDONLY) == 0 && getchar() == 'c');
    CHECK(dup2(saved, 0) == 0 && close(saved) == 0);
    unlink("/tmp/libctest.out");

    int fds[2];
    CHECK(pipe(fds) == 0);
    struct pollfd wait[2] = { { fds[0], POLLIN, 0 }, { fds[1], POLLOUT, 0 } };
    CHECK(poll(wait, 1, 20) == 0);
    CHECK(fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0);
    FAILS(read(fds[0], buf, 1), EAGAIN);
    CHECK(write(fds[1], "x", 1) == 1 && poll(wait, 2, -1) == 2 && wait[0].revents == POLLIN);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fds[0], &set);
    CHECK(select(fds[0] + 1, &set, NULL, NULL, NULL) == 1 && FD_ISSET(fds[0], &set));
    CHECK(read(fds[0], buf, 5) == 1);
    close(fds[0]);
    signal(SIGPIPE, SIG_IGN);
    FAILS(write(fds[1], "x", 1), EPIPE);
    signal(SIGPIPE, SIG_DFL);
    close(fds[1]);

    CHECK(strcmp(getenv("PATH"), "/bin") == 0 && setenv("X", "y", 1) == 0 && getenv("X")[0] == 'y');
}

static volatile int signals;
static void count_signal(int number) { signals += number; }

static void *nothing(void *p) { return p; }

static void test_time_and_signals(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    usleep(50000);
    clock_gettime(CLOCK_MONOTONIC, &b);
    long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK(ms >= 50 && ms < 500);
    clock_t used = clock();
    volatile double x = 1;
    for (int i = 0; i < 3000000; i++) x = x * 1.0000001;
    CHECK(clock() > used);

    time_t t = 1000000000;
    struct tm *tm = gmtime(&t);
    char buf[50];
    CHECK(strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %a", tm) > 0);
    CHECK(strcmp(buf, "2001-09-09 01:46:40 Sun") == 0 && mktime(tm) == t);
    CHECK(time(NULL) > 1700000000);

    struct sigaction action = { .sa_handler = count_signal };
    sigset_t set, old;
    CHECK(sigaction(SIGUSR1, &action, NULL) == 0 && raise(SIGUSR1) == 0 && signals == SIGUSR1);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    signals = 0;
    CHECK(sigprocmask(SIG_BLOCK, &set, &old) == 0 && raise(SIGUSR1) == 0 && signals == 0);
    CHECK(sigprocmask(SIG_SETMASK, &old, NULL) == 0 && signals == SIGUSR1);

    // There are no threads, but that should give an error and nothing worse
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, nothing, NULL) == EAGAIN);
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    CHECK(pthread_mutex_lock(&mutex) == 0 && pthread_mutex_unlock(&mutex) == 0);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 4);
}

// ---- With the keyboard ----

// ---- The network, with connections from this system to itself ----

static struct sockaddr_in local(int port) {
    return (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons(port),
                                 .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
}

#define ADDRESS(in) (struct sockaddr *)&(in), sizeof(in)

static int port_of(int fd) {
    struct sockaddr_in in;
    socklen_t size = sizeof(in);
    return getsockname(fd, (struct sockaddr *)&in, &size) == 0 ? ntohs(in.sin_port) : -1;
}

static int get_number(int fd, int level, int name) {
    int number = -1;
    socklen_t size = sizeof(number);
    return getsockopt(fd, level, name, &number, &size) == 0 && size == sizeof(number) ? number : -1;
}

static int ready(int fd, int events, int ms) {
    struct pollfd p = { .fd = fd, .events = events };
    return poll(&p, 1, ms) == 1 ? p.revents : 0;
}

static void test_tcp(void) {
    char buf[300];
    int one = 1;
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listener >= 0);
    struct stat st;
    CHECK(fstat(listener, &st) == 0 && S_ISSOCK(st.st_mode));
    FAILS(lseek(listener, 0, SEEK_CUR), ESPIPE);
    FAILS(accept(listener, NULL, NULL), EINVAL);
    FAILS(recv(listener, buf, 1, 0), ENOTCONN);
    CHECK(setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0);
    CHECK(get_number(listener, SOL_SOCKET, SO_REUSEADDR) == 1);
    struct sockaddr_in to = local(0), from;
    CHECK(bind(listener, ADDRESS(to)) == 0);
    FAILS(bind(listener, ADDRESS(to)), EINVAL);
    CHECK(listen(listener, 5) == 0);
    CHECK(get_number(listener, SOL_SOCKET, SO_ACCEPTCONN) == 1);
    int port = port_of(listener);
    CHECK(port > 0);
    to = local(port);

    int second = socket(AF_INET, SOCK_STREAM, 0);
    FAILS(bind(second, ADDRESS(to)), EADDRINUSE);
    struct sockaddr_in strange = to;
    strange.sin_addr.s_addr = inet_addr("203.0.113.5");
    FAILS(bind(second, ADDRESS(strange)), EADDRNOTAVAIL);
    close(second);

    int client = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(client, ADDRESS(to)) == 0);
    FAILS(connect(client, ADDRESS(to)), EISCONN);
    CHECK(ready(listener, POLLIN, 1000) == POLLIN);
    socklen_t size = sizeof(from);
    int server = accept4(listener, (struct sockaddr *)&from, &size, SOCK_CLOEXEC);
    CHECK(server >= 0 && size == sizeof(from));
    CHECK(ntohs(from.sin_port) == port_of(client) && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    size = sizeof(from);
    CHECK(getpeername(client, (struct sockaddr *)&from, &size) == 0 && ntohs(from.sin_port) == port);
    CHECK(fcntl(server, F_GETFD) == FD_CLOEXEC);

    CHECK(ready(server, POLLIN | POLLOUT, 0) == POLLOUT);
    FAILS(recv(server, buf, 10, MSG_DONTWAIT), EAGAIN);
    CHECK(send(client, "hello", 5, 0) == 5);
    CHECK(ready(server, POLLIN, 1000) == POLLIN);
    CHECK(recv(server, buf, 3, MSG_PEEK) == 3 && memcmp(buf, "hel", 3) == 0);
    int waiting = 0;
    CHECK(ioctl(server, FIONREAD, &waiting) == 0 && waiting == 5);
    CHECK(read(server, buf, sizeof(buf)) == 5 && memcmp(buf, "hello", 5) == 0);

    struct iovec pieces[3] = { { "ab", 2 }, { "", 0 }, { "cde", 3 } };
    CHECK(writev(server, pieces, 3) == 5);
    char a[2], b[10];
    struct iovec parts[2] = { { a, 2 }, { b, 10 } };
    CHECK(ready(client, POLLIN, 1000) && readv(client, parts, 2) == 5 && a[1] == 'b' && b[2] == 'e');

    struct timeval tv = { 0, 50000 };
    CHECK(setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
    FAILS(recv(client, buf, 1, 0), EAGAIN);
    CHECK(setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == 0);
    CHECK(get_number(client, IPPROTO_TCP, TCP_NODELAY) == 1);
    CHECK(get_number(client, SOL_SOCKET, SO_TYPE) == SOCK_STREAM);
    CHECK(get_number(client, SOL_SOCKET, SO_ERROR) == 0);
    FAILS(setsockopt(client, SOL_SOCKET, 9999, &one, sizeof(one)), ENOPROTOOPT);

    // More than fits, in both directions at once
    static unsigned char out[300000], in[2][300000];
    for (size_t i = 0; i < sizeof(out); i++) out[i] = i * 31 >> 3;
    size_t sent[2] = { 0 }, got[2] = { 0 };
    int fds[2] = { client, server };
    for (int i = 0; i < 2; i++) CHECK(fcntl(fds[i], F_SETFL, O_NONBLOCK) == 0);
    FAILS(read(client, buf, 1), EAGAIN);
    for (int rounds = 0; rounds < 100000 && (got[0] < sizeof(out) || got[1] < sizeof(out)); rounds++) {
        struct pollfd p[2];
        for (int i = 0; i < 2; i++)
            p[i] = (struct pollfd){ fds[i], POLLIN | (sent[i] < sizeof(out) ? POLLOUT : 0), 0 };
        if (poll(p, 2, 3000) <= 0) break;
        for (int i = 0; i < 2; i++) {
            ssize_t n;
            if (p[i].revents & POLLOUT && (n = write(fds[i], out + sent[i], sizeof(out) - sent[i])) > 0)
                sent[i] += n;
            if (p[i].revents & POLLIN && (n = read(fds[i], in[i] + got[i], sizeof(out) - got[i])) > 0)
                got[i] += n;
        }
    }
    CHECK(got[0] == sizeof(out) && memcmp(in[0], out, sizeof(out)) == 0);
    CHECK(got[1] == sizeof(out) && memcmp(in[1], out, sizeof(out)) == 0);
    for (int i = 0; i < 2; i++) CHECK(fcntl(fds[i], F_SETFL, 0) == 0);

    // The end of one direction
    CHECK(send(client, "last", 4, 0) == 4 && shutdown(client, SHUT_WR) == 0);
    CHECK(recv(server, buf, 100, MSG_WAITALL) == 4);
    CHECK(read(server, buf, 1) == 0);
    CHECK(write(server, "answer", 6) == 6);
    CHECK(read(client, buf, 100) == 6);
    signals = 0;
    signal(SIGPIPE, count_signal);
    FAILS(write(client, "x", 1), EPIPE);
    CHECK(signals == SIGPIPE);
    FAILS(send(client, "x", 1, MSG_NOSIGNAL), EPIPE);
    CHECK(signals == SIGPIPE);
    signal(SIGPIPE, SIG_DFL);
    close(server);
    CHECK(read(client, buf, 1) == 0);
    close(client);

    // Broken off
    client = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    int result = connect(client, ADDRESS(to));
    int why = errno;
    CHECK(result == 0 || why == EINPROGRESS);
    CHECK(ready(client, POLLOUT, 1000) == POLLOUT && get_number(client, SOL_SOCKET, SO_ERROR) == 0);
    server = accept(listener, NULL, NULL);
    struct linger hard = { 1, 0 };
    CHECK(setsockopt(server, SOL_SOCKET, SO_LINGER, &hard, sizeof(hard)) == 0);
    close(server);
    CHECK(ready(client, POLLIN, 1000) & POLLERR);
    FAILS(read(client, buf, 1), ECONNRESET);
    CHECK(read(client, buf, 1) == 0);
    close(client);
    close(listener);

    // Nobody there any more
    client = socket(AF_INET, SOCK_STREAM, 0);
    FAILS(connect(client, ADDRESS(to)), ECONNREFUSED);
    close(client);

    // Many at once
    listener = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listen(listener, 50) == 0);
    to = local(port_of(listener));
    int many[2][20], good = 0;
    for (int i = 0; i < 20; i++) {
        many[0][i] = socket(AF_INET, SOCK_STREAM, 0);
        good += connect(many[0][i], ADDRESS(to)) == 0;
    }
    for (int i = 0; i < 20; i++) good += (many[1][i] = accept(listener, NULL, NULL)) >= 0;
    for (int i = 0; i < 20; i++) good += write(many[0][i], &i, sizeof(i)) == sizeof(i);
    for (int i = 0; i < 20; i++) {
        int number = -1;
        good += read(many[1][i], &number, sizeof(number)) == sizeof(number) && number == i;
    }
    CHECK(good == 80);
    for (int i = 0; i < 20; i++) close(many[0][i]), close(many[1][i]);
    close(listener);
}

static void test_udp(void) {
    char buf[2000];
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = local(0), from;
    CHECK(bind(b, ADDRESS(to)) == 0);
    to = local(port_of(b));
    FAILS(send(a, "x", 1, 0), EDESTADDRREQ);
    CHECK(sendto(a, "one", 3, 0, ADDRESS(to)) == 3);
    CHECK(sendto(a, "", 0, 0, ADDRESS(to)) == 0);
    CHECK(sendto(a, "three", 5, 0, ADDRESS(to)) == 5);
    socklen_t size = sizeof(from);
    CHECK(recvfrom(b, buf, sizeof(buf), 0, (struct sockaddr *)&from, &size) == 3);
    CHECK(size == sizeof(from) && ntohs(from.sin_port) == port_of(a));
    CHECK(recv(b, buf, sizeof(buf), 0) == 0);
    char part[2];
    struct iovec v = { part, 2 };
    struct msghdr message = { .msg_iov = &v, .msg_iovlen = 1 };
    CHECK(recvmsg(b, &message, 0) == 2 && message.msg_flags & MSG_TRUNC);
    FAILS(recv(b, buf, 1, MSG_DONTWAIT), EAGAIN);
    static char big[65508];
    memset(big, 'x', sizeof(big));
    FAILS(sendto(a, big, sizeof(big), 0, ADDRESS(to)), EMSGSIZE);
    CHECK(connect(a, ADDRESS(to)) == 0);
    CHECK(send(a, big, 20000, 0) == 20000);
    static char back[70000];
    CHECK(recv(b, back, sizeof(back), 0) == 20000 && memcmp(back, big, 20000) == 0);
    close(a);
    close(b);

    // ping ourselves
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    struct icmphdr request = { .type = ICMP_ECHO, .un.echo = { 7, 9 } }, answer = { 0 };
    to = local(0);
    CHECK(sendto(fd, &request, sizeof(request), 0, ADDRESS(to)) == sizeof(request));
    CHECK(ready(fd, POLLIN, 1000) && recv(fd, &answer, sizeof(answer), 0) == sizeof(answer));
    CHECK(answer.type == ICMP_ECHOREPLY && answer.un.echo.id == 7 && answer.un.echo.sequence == 9);
    close(fd);
}

static void test_network(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 && errno == EAFNOSUPPORT) {
        printf("There is no network in this kernel\n");
        return;
    }
    close(fd);
    printf("Network\n");
    FAILS(socket(AF_INET6, SOCK_STREAM, 0), EAFNOSUPPORT);
    int null = open("/dev/null", O_RDWR);
    FAILS(listen(null, 1), ENOTSOCK);
    close(null);
    FAILS(listen(null, 1), EBADF);
    test_tcp();
    test_udp();

    int pair[2];
    char buf[10];
    for (int type = 1; type <= 2; type++) {     // SOCK_STREAM and SOCK_DGRAM
        CHECK(socketpair(AF_UNIX, type | SOCK_NONBLOCK, 0, pair) == 0);
        CHECK(fcntl(pair[1], F_GETFL) == (O_RDWR | O_NONBLOCK));
        CHECK(write(pair[0], "abc", 3) == 3 && ready(pair[1], POLLIN, 1000));
        CHECK(read(pair[1], buf, 10) == 3);
        CHECK(write(pair[1], "de", 2) == 2 && ready(pair[0], POLLIN, 1000));
        CHECK(read(pair[0], buf, 10) == 2);
        // As the input and output of another program
        if (type == SOCK_STREAM) {
            posix_spawn_file_actions_t actions;
            pid_t pid;
            int status;
            posix_spawn_file_actions_init(&actions);
            posix_spawn_file_actions_adddup2(&actions, pair[1], 1);
            CHECK(posix_spawn(&pid, "/bin/echo", &actions, NULL,
                              (char *[]){ "echo", "through", NULL }, NULL) == 0);
            CHECK(waitpid(pid, &status, 0) == pid && status == 0);
            CHECK(ready(pair[0], POLLIN, 1000) && read(pair[0], buf, 10) == 8);
            posix_spawn_file_actions_destroy(&actions);
        }
        close(pair[0]);
        close(pair[1]);
    }

    struct addrinfo want = { .ai_socktype = SOCK_STREAM }, *found = NULL;
    CHECK(getaddrinfo("localhost", "http", &want, &found) == 0 && found);
    if (found) {
        struct sockaddr_in *in = (void *)found->ai_addr;
        CHECK(in->sin_port == htons(80) && in->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
        freeaddrinfo(found);
    }
}

static void show_keys(void) {
    struct termios old, raw;
    if (tcgetattr(0, &old) != 0) {
        perror("tcgetattr");
        return;
    }
    raw = old;
    cfmakeraw(&raw);
    tcsetattr(0, TCSAFLUSH, &raw);
    printf("Press keys, and q to stop\r\n");
    fflush(stdout);
    unsigned char key = 0;
    while (key != 'q') {
        struct pollfd wait = { 0, POLLIN, 0 };
        if (poll(&wait, 1, 3000) == 0) printf("(nothing for 3 seconds)\r\n");
        else if (read(0, &key, 1) == 1) printf("%d\r\n", key);
        fflush(stdout);
    }
    tcsetattr(0, TCSAFLUSH, &old);
}

static void test_ctrl_c(void) {
    struct sigaction action = { .sa_handler = count_signal };
    sigaction(SIGINT, &action, NULL);
    char line[100];
    printf("Type a line, or Ctrl+C: ");
    fflush(stdout);
    if (fgets(line, sizeof(line), stdin)) printf("The line: %s", line);
    else printf("\n%s, and the handler ran %d times\n", strerror(errno), signals / SIGINT);
    signals = 0;
    printf("Sleeping for 5 seconds. Press Ctrl+C: ");
    fflush(stdout);
    unsigned int left = sleep(5);
    printf("\n%u seconds were left, and the handler ran %d times\n", left, signals / SIGINT);

    // Without any calls. The registers for both kinds of numbers must survive the handler.
    signals = 0;
    printf("Calculating until you press Ctrl+C: ");
    fflush(stdout);
    double x = 0;
    unsigned long n = 0, wrong = 0;
    while (signals < 3 * SIGINT && n < 20000000000UL) {
        n++;
        x += 0.5;
        if (x != n * 0.5) wrong++;
    }
    printf("\nAfter 3 times, %lu of the results were wrong\n", wrong);
}

int main(int argc, char *argv[]) {
    if (argc > 1 && strcmp(argv[1], "environment") == 0) {      // For test_programs()
        const char *value = getenv("LIBCTEST");
        return !(value && strcmp(value, "with  two spaces") == 0);
    }
    if (argc > 1 && strcmp(argv[1], "keys") == 0) {
        show_keys();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "ctrlc") == 0) {
        test_ctrl_c();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "network") == 0) {
        test_network();
        printf("%d checks, %d failed\n", checks, failures);
        return failures != 0;
    }
    printf("Text, numbers and memory\n");
    test_language();
    test_memory();
    test_files("/tmp");
    test_big_file();
    if (access("/sd", F_OK) == 0) test_files("/sd");
    printf("Programs, time and signals\n");
    test_programs();
    test_time_and_signals();
    test_network();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
