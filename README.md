# Raspberry Pi 4 Bare Metal OS

A bare-metal operating system for Raspberry Pi 4, developed and tested in QEMU.

## Features

* ✅ **Multi-core SMP** — tasks run in parallel on all 4 Cortex-A72 cores, with per-core timers and spinlocks
* ✅ **Preemptive scheduler** — round-robin across all cores with 100ms quantum, trapframe-based context switching
* ✅ **Sleep, mutexes and message queues** — waiting tasks use no CPU and wake up right away, not on the next tick
* ✅ **Virtual memory (MMU)** — identity-mapped page tables, D-cache + I-cache enabled
* ✅ **Processes with private memory** — each has its own page tables, and one that uses an address it doesn't have is stopped on its own
* ✅ **User mode and system calls** — programs run at EL0, can't touch the kernel, and ask it for services with `svc`
* ✅ **Arguments, keyboard and files for programs** — `run` passes arguments, waits for the program, and Ctrl+C stops it
* ✅ **Programs that start programs** — and wait for them, list and end tasks, and work with folders. Enough for a small shell in user mode (`run mini`)
* ✅ **ELF loader** — runs normal ELF programs from the filesystem, and refuses broken ones
* ✅ **Physical memory allocator** — 64MB managed, 2KB bitmap, kmalloc/kfree (256KB heap)
* ✅ **In-memory filesystem** — tree-structured ramfs with directories and files
* ✅ **Interactive shell** — command history, tab completion, line editing
* ✅ **UART driver** — PL011 at 115200 baud, with interrupt-driven input
* ✅ **GIC-400 + ARM Local Peripherals** — per-core interrupt routing
* ✅ **ARM Generic Timer** — 100ms tick, SMP-safe
* ✅ **EL2 → EL1 transition** — for both primary and secondary cores

## Prerequisites

Install the required tools on macOS:

```
brew install aarch64-elf-gcc
brew install qemu
```

## Project Structure

```
rpi4-bare-metal-os/
├── src/
│   ├── boot.S              - Boot code (EL2 → EL1 drop, core 0 only)
│   ├── vectors.S           - Exception vectors (IRQ trapframe save/restore)
│   ├── context.S           - Context switch (trapframe-based)
│   ├── smp_entry.S         - Secondary core trampoline (EL2→EL1, MMU, stack)
│   ├── kernel.c            - Kernel main, IRQ handler, shell + commands
│   └── drivers/
│       ├── uart.c          - UART driver (input/output)
│       ├── console.c       - Line input for programs
│       ├── timer.c         - ARM Generic Timer (SMP-safe)
│       ├── gic.c           - GIC-400 + per-core ARM Local Peripherals
│       ├── task.c          - Task scheduler (preemptive round-robin, sleep)
│       ├── sync.c          - Mutexes and message queues
│       ├── memory.c        - Page allocator + kmalloc heap
│       ├── mmu.c           - MMU with identity-mapped page tables
│       ├── vm.c            - Private memory for processes (page tables, 4KB pages)
│       ├── elf.c           - Loads ELF programs into a process's memory
│       ├── syscall.c       - System calls and faults from user mode
│       ├── fs.c            - In-memory filesystem (ramfs)
│       ├── tar.c           - Fills the filesystem from programs.tar at boot
│       └── smp.c           - Multi-core support (spinlocks, core wake)
├── user/                   - Programs that run in user mode
│   ├── start.S             - First code of every program: calls main(), then exit
│   ├── user.h, lib.c       - System calls, printf and other helpers
│   ├── user.ld             - Linker script for programs
│   ├── echo.c, cat.c, copy.c, note.c, keys.c, ls.c, rm.c, mkdir.c, ps.c, kill.c
│   ├── repeat.c, together.c, mini.c - Start other programs
│   └── hello.c, private.c, fault.c, snoop.c, spin.c
├── include/
│   ├── uart.h
│   ├── console.h
│   ├── timer.h
│   ├── gic.h
│   ├── task.h
│   ├── sync.h
│   ├── memory.h
│   ├── mmu.h
│   ├── vm.h
│   ├── syscall.h
│   ├── elf.h
│   ├── fs.h
│   ├── tar.h
│   └── smp.h
├── build/                  - Build artifacts
├── linker.ld
├── Makefile
└── README.md
```

## Building

```
make
```

This produces `kernel8.img`, the kernel, and `programs.tar`, the user programs. QEMU loads both.

## Running

```
make run
```

This launches QEMU with 4 cores (`-smp 4`). You should see:

```
========================================
  Raspberry Pi 4 OS
========================================

Initializing memory...
Initializing MMU...
  MMU enabled! Identity-mapped with caches on.
Initializing filesystem...
Setting up GIC...
Timer: 62500000 Hz
Scheduler init...
Waking secondary cores...
  4/4 cores online
Enabling IRQs...
Unpacking programs.tar...
  18 files

Ready! Type 'help' for commands.

rpi4:/> _
```

Press `Ctrl+A` then `X` to exit QEMU.

## Shell Commands

The prompt shows the current directory (`rpi4:/path>`).

### System

| Command | Description |
|---------|-------------|
| `help` | Show all commands |
| `info` | System info (CPU, cores, memory) |
| `time` | Show uptime |
| `clear` | Clear screen |
| `cpus` | Per-core status, tick counts and current task |
| `mmu` | MMU/cache register dump |
| `mem` | Memory statistics |
| `history` | Command history |

### Tasks

| Command | Description |
|---------|-------------|
| `ps` | List all tasks |
| `spawn` | Launch demo tasks (counter + spinner) |
| `burn` | Launch 3 CPU-heavy tasks that run in parallel |
| `sleep MS` | Sleep, then show how long it really took |
| `mutex` | 3 tasks add to one shared total, protected by a mutex |
| `mutex off` | The same without the mutex, so updates get lost |
| `queue` | One task sends messages to another |
| `run` | List the programs in `/bin` |
| `run NAME [ARGS]` | Run a program from `/bin` and wait until it ends |
| `run PATH [ARGS]` | Run the program in any file, such as `./hello` or `/docs/hello` |
| `run NAME [ARGS] &` | The same, without waiting. It can't read the keyboard then |
| `procs` | 2 processes use the same address without a clash |
| `fault` | A process uses memory it doesn't have and is stopped |
| `kill ID` | Terminate a task by ID |
| `top` | Live task monitor (any key to exit) |
| `memtest` | Launch memory stress test |

### Programs

| Program | Description |
|---------|-------------|
| `run echo WORDS` | Print its arguments. Double quotes keep words together: `"two  words"` |
| `run cat FILES` | Print files, or without arguments, what you type (Ctrl+D ends it) |
| `run copy FROM TO` | Copy a file |
| `run note FILE` | Add lines that you type to the end of a file |
| `run ls [FOLDER]` | List what is in a folder |
| `run rm PATHS` | Delete files and empty folders |
| `run mkdir PATHS` | Create folders |
| `run ps` | List all tasks |
| `run kill IDS` | End tasks |
| `run mini` | A very small shell in user mode, with `cd` and `exit` |
| `run repeat N NAME [ARGS]` | Run a program N times, until it fails |
| `run together NAMES` | Run programs at the same time, and tell how each one ended |
| `run keys` | Show the code of each key you press |
| `run hello` | Count down in user mode |
| `run private` | Show that two processes can use the same address |
| `run fault`, `run snoop` | Break the rules, and get stopped |
| `run spin` | Loop forever, until Ctrl+C or `kill` |

### Filesystem

| Command | Description |
|---------|-------------|
| `ls [path]` | List directory contents |
| `cd [path]` | Change directory |
| `pwd` | Print working directory |
| `mkdir PATH` | Create directory |
| `rmdir PATH` | Remove empty directory |
| `touch PATH` | Create empty file |
| `cat PATH` | Show file contents |
| `write PATH` | Write text interactively (Ctrl+D to finish) |
| `rm PATH` | Remove file |

### Memory

| Command | Description |
|---------|-------------|
| `alloc N` | Allocate N bytes from heap |
| `pgalloc` | Allocate a 4KB page |
| `pgfree ADDR` | Free page at hex address |

### Shell Features

* **Up/Down arrows** — browse command history (16 entries)
* **Tab** — auto-complete commands
* **Ctrl+C** — cancel input, or stop the program that is running
* **Ctrl+\\** — stop the program that is running, even if it catches Ctrl+C
* **Ctrl+U** — clear line
* **Ctrl+A** — jump to start of line
* **Ctrl+L** — clear screen

### Example Session

```
rpi4:/> info
Raspberry Pi 4 Bare Metal OS
CPU: ARM Cortex-A72 (ARMv8-A) x 4 cores
Timer: 62500000 Hz
Scheduler: preemptive round-robin on all cores (100ms quantum)
Max tasks: 8
Memory: 62 MB free / 64 MB total

rpi4:/> burn
Spawning 3 CPU-heavy tasks (see 'cpus' and 'ps')...

rpi4:/> cpus
CORE  STATUS   TICKS     SWITCHES  TASK
----  ------   -----     --------  ----
  0    online   15        1         burn
  1    online   15        1         shell  <-- you
  2    online   15        1         burn
  3    online   15        1         burn

rpi4:/> mkdir docs
rpi4:/> cd docs
rpi4:/docs> write hello.txt
Enter text (Ctrl+D on empty line to finish):
> Hello from bare metal!
>
Wrote 23 bytes to hello.txt
rpi4:/docs> cat hello.txt
Hello from bare metal!

rpi4:/docs> spawn
Spawning 'counter' and 'spinner'...
rpi4:/docs> ps
ID  NAME            STATE       CORE  WAITING FOR
--  ----            -----       ----  -----------
0   shell           RUNNING     0 <-- current
1   counter         BLOCKED     -     sleep
2   spinner         BLOCKED     -     sleep
```

## How It Works

### Boot Process

1. **boot.S** — Core 0 drops from EL2 to EL1, sets up stack, exception vectors, clears BSS
2. **kernel_main()** — Initializes memory allocator, MMU, filesystem, GIC, timer, scheduler
3. **smp_init()** — Writes entry point to spin table addresses (0xE0/0xE8/0xF0), sends SEV
4. **smp_entry.S** — Secondary cores drop EL2→EL1, enable MMU with shared page tables, set per-core stacks
5. **secondary_core_main()** — Each core enables its timer interrupt and becomes its own idle task until the scheduler gives it work

### Multi-Core Architecture

All 4 Cortex-A72 cores run tasks from one shared ready queue. Each core has its own timer interrupt (GIC PPI 30, enabled separately on every core). On each tick a core puts its current task back in the queue and takes the next ready one, so a task can move between cores. A core with nothing to run switches to its own idle task and sleeps in `wfi`.

* **Current task** — kept in `TPIDR_EL1`, which every core has its own copy of
* **IRQ stacks** — the interrupt handler runs on a per-core stack, so another core can resume the interrupted task as soon as the scheduler lock is released
* **Uptime** — only core 0 advances the system tick count
* **Locks** — ARMv8 spinlocks (LDAXR/STXR with WFE/SEV) protect the scheduler, the memory allocator and UART output. They are held with interrupts masked, so a task can't be switched out or killed while holding one
* **Filesystem** — protected by a mutex, so any task can use it

### Waiting and Waking

A task that has to wait calls `sched_switch()` (`vectors.S`), which saves its registers and runs the next task straight away. It stays out of the ready queue until it is woken.

* **Sleep** — sleeping tasks are in a list sorted by wake-up time. Cores set their timer to the first one if it comes before their next 100ms tick
* **Wake-up** — the task goes in the ready queue, and an idle core gets an interrupt (GIC SGI 0) to pick it up. If all 4 cores are busy, it waits its turn like any other ready task
* **Mutex** — `mutex_lock()` / `mutex_unlock()`. Waiting tasks get it in the order they asked. A task that is killed while it has a mutex locked keeps running until it unlocks it
* **Message queue** — `msgq_send()` waits while the queue is full, `msgq_receive()` while it is empty
* **Ctrl+C** — while the shell waits for a program, the interrupt handler kills that program itself, so it works even if the program never reads a key
* **Serial input** — a key press raises an interrupt (GIC 153). The handler puts the key in a 256-byte message queue, which wakes the shell. Until then the shell is asleep and uses no CPU. Any core can take the interrupt, so keys still work if one core is busy printing or has crashed
* **Rule** — never sleep, read a key, lock a mutex or use a message queue while holding a spinlock, including `uart_lock()`. The kernel prints a `BUG` message if a task does

### Processes and User Mode

A process is a task that runs a program in user mode (EL0), with its own page tables. Start one with `run NAME`, or `process_create()` with a path in the kernel. Addresses below 512GB are the kernel's, and user mode can't use them. From `PROCESS_BASE` (`0x8000000000`) up, each process has its own memory: code, constants (read-only), variables, and a 16KB stack at the very end.

* **System calls** — a program can't use the serial port or the scheduler itself. It puts a number in `x8` and arguments in `x0`-`x2`, and runs `svc #0`, which enters the kernel. The calls are listed in `include/syscall.h`: `exit`, `write`, `sleep`, `getpid`, `yield`, `open`, `close`, `read`, `read_key`, `spawn`, `wait`, `list_dir`, `remove`, `make_dir`, `change_dir`, `get_dir`, `list_tasks`, `kill` and `catch_ctrl_c`
* **Checked pointers** — the kernel only accepts addresses in the process's own memory (`vm_copy_from_user()`, `vm_copy_to_user()`), so a program can't make the kernel read or change something for it
* **Arguments** — the kernel puts them at the start of the new process's stack, and `main(int argc, char *argv[])` gets them
* **Foreground** — the process that the shell waits for has the keyboard. `read(0, ...)` gives it a whole line, which the user can edit first. `read_key()` gives it single keys
* **Starting programs** — `spawn()` starts one and returns its ID, and `wait()` sleeps until it has ended and tells how: its exit code, a fault, `kill` or Ctrl+C. A process can have 16 programs that it hasn't waited for. They go on if it ends first
* **Lending the keyboard** — with `SPAWN_KEYBOARD`, the new program gets the keyboard until it ends. Ctrl+C then stops both, unless the one that lent it used `SPAWN_SURVIVE`, which is meant for shells
* **Catching Ctrl+C** — after `catch_ctrl_c(1)`, Ctrl+C no longer stops the process while it has the keyboard itself. `read_key()` returns it as key 3, and `read(0, ...)` drops what was typed and returns an empty line. This is for a shell at its prompt. Ctrl+\\ still stops it, in case it hangs
* **Tasks** — `list_tasks()` fills an array with all tasks, and `kill()` ends one. There are no users or permissions: a program can end any task except the kernel's shell
* **Folders** — `list_dir()` fills an array with what is in a folder, `make_dir()` creates one, and `remove()` deletes a file or an empty folder
* **Current folder** — each process has its own, where relative paths start. It gets that of whoever started it, and `change_dir()` changes it for that process only. A folder can be deleted while a process is in it. Then nothing can be created there, and `get_dir()` fails
* **Files** — `open()` returns a number, from 3 up, that `read()`, `write()` and `close()` take. A process can have 8 open. The kernel closes them when it ends, for whatever reason. A removed file keeps its content until nobody has it open.
* **Faults** — a process that uses memory it doesn't have, or an instruction reserved for the kernel, is stopped. Everything else keeps running. A fault in the kernel itself still halts that core with a report
* **Two stacks** — the program uses the one in its private memory, the kernel uses `task->stack` while it handles a system call or interrupt
* **Switching** — the scheduler loads the next task's page tables along with its registers. TLB entries are tagged per process (ASID), so nothing has to be flushed
* **Ending** — private memory and page tables are freed when a process exits, is killed, or faults
* **No FP/SIMD** — the scheduler doesn't save those registers, so programs are compiled without them

### Loading a Program

The filesystem is in RAM and starts empty. `make` puts the programs in `programs.tar`, which QEMU (or the Pi's firmware) loads at `0x08000000`, next to the kernel. At boot, `tar.c` copies its files into the filesystem.

`run NAME` then reads `/bin/NAME`, an ELF file as the linker wrote it. `elf.c` checks it, gives the process memory for each segment in the file with the right permissions, and copies the segments there:

* **Code** — can be read and run
* **Constants** — can only be read
* **Variables** — can be read and written. Those that start at zero aren't in the file, only their size

The file isn't trusted: a broken one, or one for another processor, gives an error. Programs have to be linked at a fixed address in private memory (`user/user.ld` does that), without shared libraries.

### Adding a Program

1. Write `user/NAME.c` with a `main()`, with or without `argc` and `argv`. It can use what is in `user/user.h`
2. `make run`, then `run NAME`

### Memory Layout

| Address Range | Size | Description |
|---------------|------|-------------|
| `0x00000000 - 0x0007FFFF` | 512KB | Firmware / spin table |
| `0x00080000 - 0x0009FFFF` | ~128KB | Kernel code + data + BSS |
| `0x000A0000+` | ~64MB | Page allocator + heap |
| `0x08000000` | up to 16MB | `programs.tar`, read once at boot |
| `0x8000000000+` | — | Private memory, different in each process |
| `0xC0000000 - 0xFFFFFFFF` | 1GB | Device memory (MMIO) |
| `0xFE000000` | — | BCM2711 peripherals (UART, GPIO) |
| `0xFF800000` | — | ARM Local Peripherals (timer routing) |
| `0xFF840000` | — | GIC-400 (distributor + CPU interface) |

### MMU Configuration

* 4KB granule, 48-bit virtual address space
* 2MB block descriptors at L2 for the kernel (16KB of page tables), 4KB pages for process memory
* RAM: Normal memory, write-back cacheable, inner shareable
* Devices: Device-nGnRnE, outer shareable
* Identity mapped (VA == PA)

## Technical Details

* **Architecture**: ARMv8-A (AArch64)
* **CPU**: Cortex-A72 × 4 cores
* **Execution Level**: EL1 for the kernel (drops from EL2 at boot), EL0 for programs
* **UART**: PL011, 115200 baud, 8N1
* **Timer**: ARM Generic Timer (CNTP), 62.5 MHz
* **Scheduler**: Preemptive round-robin, 100ms quantum, max 8 tasks
* **Memory**: 64MB managed, 4KB pages, 256KB kmalloc heap
* **Filesystem**: In-memory ramfs, 64 nodes, 1MB max file size

## Debugging

```
make debug
```

In another terminal:

```
aarch64-elf-gdb kernel8.elf
(gdb) target remote localhost:1234
(gdb) break kernel_main
(gdb) continue
```
