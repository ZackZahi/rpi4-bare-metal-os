// syscall.h - System calls: how a program in user mode asks the kernel for something
//
// The program puts the number of the call in x8 and its arguments in x0, x1
// and x2, then runs `svc #0`. That instruction switches the core to kernel mode
// and jumps to the kernel's exception vector. The result comes back in x0, and
// every other register is unchanged.
//
// Shared by the kernel, the user programs and assembly files.

#ifndef SYSCALL_H
#define SYSCALL_H

#define SYS_EXIT    0   // exit(code): end this process. Doesn't return.
#define SYS_WRITE   1   // write(fd, buf, size): returns bytes written, or -1
#define SYS_SLEEP   2   // sleep(ms)
#define SYS_GETPID  3   // getpid(): returns this process's task ID
#define SYS_YIELD   4   // yield(): let another task run
#define SYS_OPEN    5   // open(path, flags): returns a number for the file, or -1
#define SYS_CLOSE   6   // close(fd): returns 0, or -1
#define SYS_READ    7   // read(fd, buf, size): returns bytes read, 0 at the end, or -1
#define SYS_READKEY 8   // read_key(): waits for one key, without echo. Returns it, or -1.
#define SYS_SPAWN   9   // spawn(path, argv, flags): starts a program. Returns its task ID, or -1.
#define SYS_WAIT    10  // wait(id, end, flags): waits until a program we started has ended.
                        //   Returns its ID, or -1 if there is no such program. If we lent
                        //   it the keyboard, we have that back then.
#define SYS_LIST    11  // list_dir(path, entries, max): fills in up to max entries. Returns
                        //   how many there are in the folder, or -1.
#define SYS_REMOVE  12  // remove(path): deletes a file or an empty folder. Returns 0, or -1.

// The numbers (fd) that are open from the start. Files get higher ones.
#define FD_KEYBOARD 0   // read() waits for a whole line. Only in the foreground.
#define FD_OUTPUT   1
#define FD_ERRORS   2   // Same place as FD_OUTPUT: the serial port
#define FD_FILES    3   // The first file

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
                            // program, but not us. Otherwise it stops both.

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
#define END_KILLED  2       // With the shell's kill command
#define END_CTRL_C  3

#define DIR_NAME_MAX 32

// What is in a folder, from list_dir()
typedef struct {
    char name[DIR_NAME_MAX];
    unsigned long size;     // Bytes in the file
    unsigned long is_dir;   // 1 for a folder, 0 for a file
} dir_entry_t;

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
