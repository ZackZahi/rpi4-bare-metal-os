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
                        //   Waits for it, unless the argument is KEY_NOWAIT.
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
                        //   length. ERR_NOT_FOUND if the folder was deleted.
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

// Ctrl+C as a key, for a process that used catch_ctrl_c(). read_key() returns this.
// read() throws away what the user had typed and returns an empty line. Ctrl+\ stops
// the process anyway, in case it hangs.
#define KEY_CTRL_C  3

#define KEY_NOWAIT  1   // Argument of SYS_READKEY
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

// Flags for open(). It needs at least one of the first two, and the last three
// only work together with OPEN_WRITE.
#define OPEN_READ       1
#define OPEN_WRITE      2
#define OPEN_CREATE     4   // Create the file if it doesn't exist
#define OPEN_TRUNCATE   8   // Make it empty
#define OPEN_APPEND     16  // Always write at the end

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

#define DIR_NAME_MAX 32
#define DIR_PATH_MAX 128    // Room for the longest path that a call takes or returns

// What is in a folder, from list_dir()
typedef struct {
    char name[DIR_NAME_MAX];
    unsigned long size;     // Bytes in the file
    unsigned long is_dir;   // 1 for a folder, 0 for a file
} dir_entry_t;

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
