// syscall.h - System calls: how a program in user mode asks the kernel for something
//
// The program puts the number of the call in x8 and its arguments in x0 to
// x3, then runs `svc #0`. That instruction switches the core to kernel mode
// and jumps to the kernel's exception vector. The result comes back in x0, and
// every other register is unchanged.
//
// A result below 0 means that the call failed, and is one of the ERR_... numbers below.
//
// Shared by the kernel, the user programs and assembly files.

#ifndef SYSCALL_H
#define SYSCALL_H

#define SYS_EXIT    0   // exit(code): end this process. Doesn't return.
#define SYS_WRITE   1   // write(fd, buf, size): returns bytes written. If it can't write all of it,
                        //   that is less than size, and the next call says why.
#define SYS_SLEEP   2   // sleep(ms)
#define SYS_GETPID  3   // getpid(): returns this process's task ID
#define SYS_YIELD   4   // yield(): let another task run
#define SYS_OPEN    5   // open(path, flags): returns a number for the file
#define SYS_CLOSE   6   // close(fd): returns 0
#define SYS_READ    7   // read(fd, buf, size): returns bytes read, or 0 at the end
#define SYS_READKEY 8   // read_key(), try_key(): one key, without echo. Returns it.
                        //   Waits for it, unless the argument is KEY_NOWAIT. With
                        //   KEY_ONLY_CTRL_C it only takes a Ctrl+C, and what was typed before
                        //   it. Other keys stay for whoever reads next.
#define SYS_SPAWN   9   // spawn(path, argv, flags): starts a program. Returns its task ID.
                        //   spawn_with(path, argv, flags, fds): the same, with SPAWN_FILES.
#define SYS_WAIT    10  // wait(id, end, flags): waits until a program we started has ended.
                        //   Returns its ID. If we lent it the keyboard, we have that
                        //   back then.
#define SYS_LIST    11  // list_dir(path, entries, max): fills in up to max entries. Returns
                        //   how many there are in the folder.
#define SYS_REMOVE  12  // remove(path): deletes a file or an empty folder. Returns 0.
#define SYS_MAKEDIR 13  // make_dir(path): creates a folder. Returns 0.
#define SYS_CHDIR   14  // change_dir(path): changes this process's current folder, where
                        //   relative paths start. Returns 0.
#define SYS_GETDIR  15  // get_dir(buf, size): the path of the current folder. Returns its
                        //   length. ERR_NOT_FOUND if the folder was deleted. With a third
                        //   argument above 0, it is the folder that is open with that number.
#define SYS_TASKS   16  // list_tasks(tasks, max): fills in up to max entries. Returns how
                        //   many tasks there are.
#define SYS_KILL    17  // kill(id): ends a task. Returns 0, 1 if it is busy in the kernel
                        //   and will end when that is done. Not for the kernel's own task
                        //   or this process itself.
#define SYS_CATCH   18  // catch_ctrl_c(on): with on = 1, Ctrl+C no longer stops this
                        //   process while it has the keyboard itself. It is a key then.
                        //   0 turns that off. Returns 0.
#define SYS_INFO    19  // system_info(info): fills in a system_info_t. Returns 0.
#define SYS_PIPE    20  // make_pipe(fds): what is written to fds[1] can be read from fds[0].
                        //   Reading gives 0 once everyone has closed fds[1]. Writing
                        //   gives ERR_PIPE once everyone has closed fds[0]. Returns 0.
#define SYS_KIND    21  // fd_kind(fd): returns KIND_...
#define SYS_DISK    22  // disk_info(info): fills in a disk_info_t about the SD card, the
                        //   folder /sd. Returns 0.
#define SYS_HEAP    23  // resize_heap(size): the heap is memory of this process that starts empty
                        //   and can grow and shrink at its end. This makes it size bytes big,
                        //   rounded up to whole pages. New memory is zeroed. Returns the address
                        //   where it starts, which never changes. For programs, malloc() does
                        //   this.
#define SYS_SCREEN  24  // screen_info(info): fills in a screen_info_t. Returns 0.
#define SYS_DRAW    25  // draw(area): copies pixels to a part of the screen, and returns 0. Only in
                        //   the foreground. From then on the screen shows what the process
                        //   draws instead of text, until it ends or calls draw(0).
#define SYS_SEEK    26  // seek(fd, offset, from): where the next read or write in a file starts.
                        //   from is SEEK_FROM_... Returns the new position. It can be after the
                        //   end: writing there fills the gap with zeroes.
#define SYS_PATHINFO 27 // path_info(path, info): fills in a file_info_t. Returns 0.
#define SYS_FDINFO  28  // fd_info(fd, info): the same for an open file
#define SYS_RENAME  29  // rename(old, new): changes the path of a file or folder. If there is a
                        //   file at new, this replaces it. Returns 0. ERR_OTHER_DISK if
                        //   one is on the SD card and the other isn't.
#define SYS_RESIZE  30  // resize_file(fd, size): cuts off the end, or adds zeroes. Returns 0.
#define SYS_SETTIME 31  // set_file_time(path, us): when it was last changed. Returns 0.
#define SYS_COPYFD  32  // copy_fd(fd, to, exact): a second number for the same open file, which
                        //   shares its position. exact = 1: that number is to, and what was
                        //   open there is closed. 0: the first free one from to up. Returns it.
#define SYS_READDIR 33  // read_folder(fd, entries, max): the next entries of an open folder.
                        //   Returns how many it filled in, or 0 at the end.
#define SYS_CLOCK   34  // get_clock(which): CLOCK_..., in microseconds
#define SYS_SETCLOCK 35 // set_clock(us): what CLOCK_DATE returns now. Returns 0.
#define SYS_MAP     36  // map_memory(size): new zeroed memory, rounded up to whole pages. Returns
                        //   its address. It isn't part of the heap.
#define SYS_UNMAP   37  // unmap_memory(address, size): gives whole pages of that back. Returns 0.
#define SYS_READY   38  // fd_ready(fd): would reading or writing have to wait? Returns READY_...
#define SYS_RAWOUT  39  // raw_output(on): normally, '\n' also goes back to the start of the line
                        //   on the serial port and the screen. on = 1 turns that off for this
                        //   process. Returns 0.
#define SYS_TEXTSIZE 40 // text_size(rows, columns): this process only uses this part of the second
                        //   page of text, which ESC [ ? 1049 h shows, because the terminal on the
                        //   serial port is smaller than the screen. 0, 0 = all of it. Only in the
                        //   foreground. If that page shows now, a new size clears it. Returns 0.
#define SYS_ONCTRLC 41  // on_ctrl_c(function): for a process that used catch_ctrl_c(). While a
                        //   Ctrl+C waits that it hasn't read, this interrupts what it calculates
                        //   and calls function(), up to 10 times per second. So it also
                        //   notices Ctrl+C in a loop that makes no system calls. 0 turns that
                        //   off. Returns 0. The function can use the process's stack below the
                        //   stack pointer, has to keep the floating point registers as they are,
                        //   and must end with SYS_RESUME. It isn't interrupted itself.
#define SYS_RESUME  42  // resume(): go on where that interrupted the process, with all
                        //   registers as they were. ERR_ARGUMENT if it didn't.
#define SYS_SETENV  43  // set_environment(text, size): up to ENVIRONMENT_MAX bytes that the programs
                        //   that this process starts from now on get, and those that they start,
                        //   and so on. The kernel doesn't care what it is. The C library puts
                        //   NAME=VALUE there, each with a 0 at the end. Returns 0.
#define SYS_GETENV  44  // get_environment(buf, size): copies that to buf. Returns how long it is, even
                        //   if that is more than size. ERR_NOT_FOUND if nobody has set it.
#define SYS_NETINFO 45  // network_info(info): fills in a network_info_t. Returns 0.

// Sockets. An address is ip << 16 | port, with the ip as in network_info_t. None of these calls waits. If
// something takes time, they return ERR_WAIT, and wait_change() helps to know when to try again.
// read(), write(), close(), fd_ready() and so on also work for a socket, and those two do wait.
#define SYS_SOCKET  46  // open_socket(kind): SOCKET_... Returns a number for the socket, as open() does.
#define SYS_BIND    47  // bind(fd, address): which address and port of this system it is for. 0 for the
                        //   ip means any, and for the port, that the kernel chooses. Returns 0.
#define SYS_CONNECT 48  // connect(fd, address): start to connect it. For TCP this gives ERR_WAIT, and
                        //   socket_info() says what came out of it. For others, it only chooses
                        //   who they send to and hear from, and returns 0.
#define SYS_LISTEN  49  // listen(fd, backlog): others can connect to it now, and so many of them can
                        //   wait for accept(). Returns 0.
#define SYS_ACCEPT  50  // accept(fd): returns a number for the next connection
#define SYS_SEND    51  // send(fd, buf, size, address): returns bytes sent, which can be less than size
                        //   for TCP. address is 0 if the socket is connected.
#define SYS_RECEIVE 52  // receive(fd, buf, size, info): returns bytes received. 0 means the end, but
                        //   only for TCP. info is a receive_info_t.
#define SYS_SOCKINFO 53 // socket_info(fd, info): fills in a socket_info_t. Returns 0.
#define SYS_SOCKOPT 54  // socket_option(fd, option, value): changes a setting, SOCKET_... Returns 0. If
                        //   value is below 0, it changes nothing and returns the setting.
#define SYS_CHANGE  55  // wait_change(seen, ms): returns how often a pipe, a socket or the keyboard has
                        //   changed, as soon as that isn't `seen` any more, or when the time is over. To
                        //   wait for one of several things: call it with seen = -1, look at all
                        //   of them, and if nothing is ready, call it with what it returned.

// What went wrong. error_text() in user/lib.c has a text for each.
#define ERR_ARGUMENT        (-1)    // No such call, or an argument that makes no sense
#define ERR_ADDRESS         (-2)    // An address that isn't the process's own memory
#define ERR_NOT_FOUND       (-3)    // No such file or folder
#define ERR_EXISTS          (-4)
#define ERR_NOT_FOLDER      (-5)    // Something that must be a folder is a file
#define ERR_IS_FOLDER       (-6)    // Something that must be a file is a folder
#define ERR_NOT_EMPTY       (-7)    // The folder still has something in it
#define ERR_NAME            (-8)    // Too long, or a character that isn't allowed
#define ERR_READ_ONLY       (-9)    // The file on the SD card is marked as read-only
#define ERR_IN_USE          (-10)   // Can't empty a file that this process has open to read
#define ERR_NOT_OPEN        (-11)   // No open file with this number, or not open for this
#define ERR_TOO_MANY_FILES  (-12)   // This process can't open any more
#define ERR_NO_MEMORY       (-13)
#define ERR_DISK_FULL       (-14)
#define ERR_TOO_BIG         (-15)   // The file, or what has to fit somewhere
#define ERR_CARD            (-16)   // There is no SD card, or reading or writing it failed
#define ERR_PIPE            (-17)   // Nobody reads from this pipe any more
#define ERR_KEYBOARD        (-18)   // The process is in the background, so it can't draw either
#define ERR_NOT_PROGRAM     (-19)   // Not a file that spawn() can start
#define ERR_TOO_MANY_TASKS  (-20)   // In total, or that this process didn't wait for
#define ERR_NO_TASK         (-21)   // No such task, or for wait(): not one that we started
#define ERR_NOT_ALLOWED     (-22)   // Such as ending the kernel's own task
#define ERR_SCREEN          (-23)   // There is no screen
#define ERR_NO_POSITION     (-24)   // A pipe or the serial port has no position
#define ERR_OTHER_DISK      (-25)   // Only a copy can go from the SD card to RAM or back
#define ERR_NO_NETWORK      (-26)   // The kernel was built without it, or had no memory for it
#define ERR_WAIT            (-27)   // Not yet. Try again later.
#define ERR_REFUSED         (-28)   // Nobody listens at that port
#define ERR_RESET           (-29)   // The other side has broken off the connection
#define ERR_NO_ANSWER       (-30)   // The other side doesn't answer
#define ERR_NO_ROUTE        (-31)   // No way to that address, such as without a cable
#define ERR_ADDRESS_USED    (-32)   // Another socket has this port
#define ERR_NO_ADDRESS      (-33)   // This system doesn't have that address
#define ERR_NOT_CONNECTED   (-34)
#define ERR_CONNECTED       (-35)   // It is already
#define ERR_NOT_SOCKET      (-36)

// Ctrl+C as a key, for a process that used catch_ctrl_c(). read_key() returns this.
// read() throws away what the user had typed and returns an empty line. Ctrl+\ stops
// the process anyway, in case it hangs.
#define KEY_CTRL_C  3

#define KEY_NOWAIT  1   // Argument of SYS_READKEY
#define KEY_ONLY_CTRL_C 2
#define KEY_NONE    256 // What it returns then, if no key was pressed

// The numbers (fd) that are open from the start. They are the serial port, unless
// whoever started the program chose a file or a pipe (SPAWN_FILES). A program gives
// them on to those that it starts. Files get higher numbers. What is written to the
// serial port also appears on the screen.
#define FD_KEYBOARD 0   // read() waits for a whole line. Only in the foreground.
#define FD_OUTPUT   1
#define FD_ERRORS   2   // For messages that should be seen even if FD_OUTPUT is a file
#define FD_FILES    3   // The first file

#define KIND_SERIAL 0   // The keyboard or the screen
#define KIND_FILE   1
#define KIND_PIPE   2
#define KIND_FOLDER 3
#define KIND_NULL   4   // /dev/null: reading gives nothing, and what is written is gone
#define KIND_SOCKET 5

// These paths aren't in any folder, but open() and path_info() know them
#define PATH_NULL   "/dev/null"
#define PATH_SERIAL "/dev/tty"  // The keyboard and the screen, even if 0 or 1 are files

// Flags for open(). It needs at least one of the first two. OPEN_CREATE, OPEN_TRUNCATE,
// OPEN_APPEND and OPEN_NEW only work together with OPEN_WRITE.
#define OPEN_READ       1
#define OPEN_WRITE      2
#define OPEN_CREATE     4   // Create the file if it doesn't exist
#define OPEN_TRUNCATE   8   // Make it empty
#define OPEN_APPEND     16  // Always write at the end
#define OPEN_NEW        32  // With OPEN_CREATE: give ERR_EXISTS if it does exist
#define OPEN_FOLDER     64  // Only with OPEN_READ: a folder, for read_folder()

// For seek()
#define SEEK_FROM_START 0
#define SEEK_FROM_HERE  1
#define SEEK_FROM_END   2

// For get_clock()
#define CLOCK_DATE      0   // Since 1 January 1970 in UTC. The Pi has no clock that runs while it
                            // is off, so this can be wrong until someone sets it.
#define CLOCK_UPTIME    1   // Since power-on
#define CLOCK_PROGRAM   2   // How long this process has used a core

// From fd_ready()
#define READY_READ      1   // There is something, or the end
#define READY_WRITE     2
#define READY_ERROR     4   // Something went wrong with a socket, or nobody reads from a pipe
#define READY_HANGUP    8   // Only for sockets: the connection is over, or there never was one

// For open_socket()
#define SOCKET_TCP      0
#define SOCKET_UDP      1
#define SOCKET_PING     2   // Sends and receives ICMP messages, without what is around them
#define SOCKET_RAW_ICMP 3   // The same, but what it receives starts with the IP header

// States of a socket
#define SOCKET_IS_NEW           0
#define SOCKET_IS_CONNECTING    1
#define SOCKET_IS_CONNECTED     2   // Also after the other side has ended it
#define SOCKET_IS_LISTENING     3
#define SOCKET_IS_ENDED         4   // Connecting failed, or the connection broke

// For socket_option(). 1 is on and 0 is off, if nothing else is said.
#define SOCKET_REUSE        0   // bind() can take a port that was in use a moment ago
#define SOCKET_NO_DELAY     1   // Send small pieces at once
#define SOCKET_KEEP_ALIVE   2   // Notice if the other side is gone, even if nobody sends
#define SOCKET_KEEP_IDLE    3   // For that: after how many quiet seconds to ask the first time,
#define SOCKET_KEEP_EVERY   4   // after how many again,
#define SOCKET_KEEP_COUNT   5   // and how many times
#define SOCKET_ABORT        6   // close() breaks it off, and throws away what isn't sent yet
#define SOCKET_TTL          7   // How many routers a packet can go through, 1 to 255
#define SOCKET_OPTIONS      8
// These two do something
#define SOCKET_SHUT_DOWN    100 // value is SHUT_INPUT, SHUT_OUTPUT or both: that direction ends
#define SOCKET_TAKE_ERROR   101 // Returns what went wrong, ERR_..., or 0. Then it forgets that.

#define SHUT_INPUT          1
#define SHUT_OUTPUT         2

#define RECEIVE_PEEK        1   // For receive(): leave it there for the next time

// Flags for spawn()
#define SPAWN_KEYBOARD  1   // If we have the keyboard, the program gets it until it ends
#define SPAWN_SURVIVE   2   // Only with SPAWN_KEYBOARD, for shells: Ctrl+C stops the
                            // program, but not us. Otherwise it stops both, even
                            // if we used catch_ctrl_c().
#define SPAWN_FILES     4   // fds has 3 numbers of files that we have open. They become
                            // the program's 0, 1 and 2. Otherwise it gets our own.
#define SPAWN_JOIN      8   // Only with SPAWN_KEYBOARD: if a program that we started has
                            // the keyboard now, they share it. We get it back when all
                            // of them have ended, and Ctrl+C stops all of them.

// For wait()
#define WAIT_ANY        0   // As the id: whichever program ends first
#define WAIT_NOTHING    1   // As a flag: don't wait. Returns 0 if it is still running.

#ifndef __ASSEMBLER__

// How a program ended, from wait()
typedef struct {
    int reason;             // END_...
    int code;               // What it gave to exit(), if the reason is END_EXIT
} process_end_t;

#define END_EXIT    0       // It called exit(), or main() returned
#define END_FAULT   1       // It did something it may not
#define END_KILLED  2       // With kill()
#define END_CTRL_C  3       // Or Ctrl+\ (see KEY_CTRL_C)

#define DIR_NAME_MAX 256    // With the 0 at the end. FAT32 doesn't allow longer ones either.
#define ENVIRONMENT_MAX 32768

#define DIR_PATH_MAX 512    // Room for the longest path that a call takes or returns

// What is in a folder, from list_dir() and read_folder()
typedef struct {
    char name[DIR_NAME_MAX];
    unsigned long size;     // Bytes in the file
    unsigned long is_dir;   // 1 for a folder, 0 for a file
    unsigned long changed;  // As in file_info_t
    unsigned long id;
} dir_entry_t;

// A file or folder, from path_info() and fd_info()
typedef struct {
    unsigned long kind;     // KIND_...
    unsigned long size;     // Bytes in a file
    unsigned long changed;  // When, in microseconds since 1970. For the SD card, that is
                            // rounded to 2 seconds, and never before 1980.
    unsigned long id;       // Another file on the same disk has another number
    unsigned long disk;     // 0 = RAM, 1 = the SD card
    unsigned long read_only;
    unsigned long flags;    // Only from fd_info(): OPEN_..., how it was opened
} file_info_t;

// A task, from list_tasks()
typedef struct {
    unsigned int id;        // 0 is the kernel's own
    unsigned int parent;    // ID of the process that started it, or 0 if none did.
                            // That one can have ended already.
    int state;              // STATE_...
    int core;               // The core it runs on, or -1
    char name[32];
    char waiting_for[16];   // Such as "sleep", if the state is STATE_WAITING
    unsigned long sleep_left;   // Milliseconds, if it sleeps
} task_info_t;

#define STATE_READY   0     // Could run, but all cores are busy
#define STATE_RUNNING 1
#define STATE_WAITING 2

#define SYSTEM_CORES 4

// The whole system, from system_info()
typedef struct {
    unsigned long uptime;       // Microseconds since power-on
    unsigned long timer_hz;     // Speed of the hardware timer
    unsigned long page_size;    // In bytes
    unsigned long pages;        // Memory that the kernel can hand out
    unsigned long pages_free;
    unsigned long max_tasks;    // How many there can be at once
    struct {
        unsigned long online;   // 1, or 0 if it never started or has crashed
        unsigned long ticks;    // Timer ticks, 10 per second
        unsigned long switches; // Times it switched to another task
    } core[SYSTEM_CORES];
} system_info_t;

// The SD card, from disk_info(). In bytes.
typedef struct {
    unsigned long size;
    unsigned long free;
} disk_info_t;

// The network, from network_info(). An address such as 10.0.2.15 is the number 0x0A00020F here, and 0
// means that there is none.
#define NAME_SERVERS 2

typedef struct {
    unsigned int adapter;           // Is there an adapter?
    unsigned int link;              // And does it have a cable?
    unsigned char mac[6];           // The adapter's own address
    unsigned int ip;
    unsigned int mask;              // Who is in the same network: those with the same bits here
    unsigned int router;            // The way to everyone else
    unsigned int name_server[NAME_SERVERS];
    unsigned long received, sent;   // Frames
    unsigned long received_bytes, sent_bytes;
    unsigned long errors;
} network_info_t;

// The screen, from screen_info(). Text uses the same screen.
typedef struct {
    unsigned int width, height;     // In pixels
    unsigned int columns, rows;     // In characters
} screen_info_t;

// For draw(): a part of the screen, and what goes there. It must fit on the screen.
typedef struct {
    unsigned int x, y;              // Its top left corner. 0, 0 is that of the screen.
    unsigned int width, height;
    const unsigned int *pixels;     // Each is 0xRRGGBB. The first one is the top left.
    unsigned int stride;            // Pixels from one line to the next in there. If you only
                                    // have these, that is the width. Use more to take
                                    // a part of a bigger picture.
} screen_area_t;

// For receive()
typedef struct {
    unsigned long flags;    // The program fills this in: RECEIVE_PEEK or 0
    unsigned long from;     // Address of who has sent it
    unsigned long size;     // How long the message was. What didn't fit is gone.
} receive_info_t;

// From socket_info()
typedef struct {
    unsigned long kind;     // SOCKET_TCP and so on
    unsigned long state;    // SOCKET_IS_...
    unsigned long local;    // Our address
    unsigned long remote;   // And that of the other side, or 0
    unsigned long readable; // Bytes that have arrived. For UDP and ICMP, of the first message.
} socket_info_t;

#ifndef USER_PROGRAM

// Decide what this core's user mode may do. Each core calls it once, before it
// runs any process.
void user_mode_init_core(void);

// Called from vectors.S when user mode makes a system call or causes a fault.
// regs: the program's saved x0-x30, which are restored when it continues.
void user_exception_c(unsigned long *regs);

#endif
#endif

#endif // SYSCALL_H
