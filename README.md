# Raspberry Pi 4 Bare Metal OS

A bare-metal operating system for Raspberry Pi 4, developed and tested in QEMU.

## Features

* ✅ **Multi-core SMP** — tasks run in parallel on all 4 Cortex-A72 cores, with per-core timers and spinlocks
* ✅ **Preemptive scheduler** — round-robin across all cores with 100ms quantum, trapframe-based context switching
* ✅ **Sleep, mutexes and message queues** — waiting tasks use no CPU and wake up right away, not on the next tick
* ✅ **Virtual memory (MMU)** — identity-mapped page tables, D-cache + I-cache enabled
* ✅ **Processes with private memory** — each has its own page tables, and one that uses an address it doesn't have is stopped on its own
* ✅ **User mode and system calls** — programs run at EL0, can't touch the kernel, and ask it for services with `svc`
* ✅ **Arguments, keyboard and files for programs** — the shell passes arguments, waits for the program, and Ctrl+C stops it
* ✅ **Programs that start programs** — and wait for them, list and end tasks, and work with folders. The shell is one of them
* ✅ **Memory on demand** — programs have `malloc()`, `calloc()`, `realloc()` and `free()`, up to all the RAM there is
* ✅ **Floating point for programs** — `float`, `double` and SIMD, `printf("%.2f")`, and functions such as `sin()` and `log()`
* ✅ **C library** — [musl](https://musl.libc.org), so that existing C programs such as Lua can be built for this OS
* ✅ **vim** — the real [editor](https://www.vim.org), version 9.2, with syntax colors, its help, and filters, on the serial port and on HDMI
* ✅ **Python** — the real one, [CPython](https://www.python.org) 3.15, with its prompt and most of its standard library
* ✅ **ELF loader** — runs normal ELF programs from the filesystem, and refuses broken ones
* ✅ **Physical memory allocator** — all the RAM of the board (1 to 8GB), one bit per 4KB page, kmalloc/kfree (256KB heap)
* ✅ **In-memory filesystem** — tree-structured ramfs with directories and files
* ✅ **SD card** — a FAT32 card is the folder `/sd`. Files there stay when the power is off, and any computer can read them
* ✅ **Interactive shell** — a user-mode program with pipes, output to files, scripts, wildcards, command history and tab completion. If it crashes, the kernel starts it again
* ✅ **Screen on HDMI** — shows the same text as the serial port, and programs can draw on it
* ✅ **USB keyboard** — types in the shell and in programs, next to the serial port. It can be plugged in at any time, also into a hub
* ✅ **USB network adapter** — sends and receives Ethernet frames
* ✅ **Network** — TCP/IP with the library lwIP, an address from DHCP, and sockets for programs in C and Python. Python's web server runs on it
* ✅ **Clock** — files have dates. QEMU gets the time from your computer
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

`make run` also uses `python3`, once, to make an SD card for QEMU. macOS has it if you have `make`.

The first `make` downloads the C library (1MB) from musl.libc.org with `curl`, checks that it is the right file, and builds it. That takes less than a minute, and `make clean` keeps the result. `make C_LIBRARY=no` leaves it out, with the programs that need it.

It also downloads vim (20MB) from github.com, and builds that in a minute or two. Use `make -j8` to have your computer do 8 files at a time. `make VIM=no` leaves it out. It uses `python3` too.

And it downloads Python (35MB) and zlib from github.com. That takes the longest, about 5 minutes with 4 files at a time. It builds Python twice: first a small one for your computer, which compiles the standard library, and then the one for the Pi. `make PYTHON=no` leaves it out.

The network library, lwIP (1MB), comes from github.com too. `make NETWORK=no` builds the OS without it.

## Project Structure

```
rpi4-bare-metal-os/
├── src/
│   ├── boot.S              - Boot code (EL2 → EL1 drop, core 0 only)
│   ├── vectors.S           - Exception vectors (IRQ trapframe save/restore)
│   ├── context.S           - Context switch (trapframe-based)
│   ├── smp_entry.S         - Secondary core trampoline (EL2→EL1, MMU, stack)
│   ├── fp.S                - Saves and loads the floating point registers
│   ├── kernel.c            - Kernel main, IRQ handler, starts the shell
│   ├── monitor.c           - Small console in the kernel, to test its parts
│   └── drivers/
│       ├── uart.c          - UART driver (input/output)
│       ├── console.c       - Line input for programs
│       ├── timer.c         - ARM Generic Timer (SMP-safe)
│       ├── gic.c           - GIC-400 + per-core ARM Local Peripherals
│       ├── task.c          - Task scheduler (preemptive round-robin, sleep)
│       ├── sync.c          - Mutexes and message queues
│       ├── memory.c        - Page allocator + kmalloc heap
│       ├── mailbox.c       - Asks the firmware how much RAM there is, for clock rates and for a screen
│       ├── screen.c        - Text and pictures on the HDMI port
│       ├── font.c          - The letters for that
│       ├── usb.c          - USB devices: hubs, keyboards and network adapters
│       ├── dwc2.c         - USB controller driver
│       ├── keyboard.c     - Turns the keys of a USB keyboard into characters
│       ├── usb_net.c      - USB network adapters
│       ├── net.c          - The network: gives frames to lwIP, and gets an address
│       ├── socket.c       - Sockets for programs
│       ├── net_none.c     - Instead of that, for `make NETWORK=no`
│       ├── mmu.c           - MMU with identity-mapped page tables
│       ├── vm.c            - Private memory for processes (page tables, 4KB pages)
│       ├── elf.c           - Loads ELF programs into a process's memory
│       ├── syscall.c       - System calls and faults from user mode
│       ├── fs.c            - The filesystem: files in RAM (ramfs), and /sd on the card
│       ├── fat.c           - FAT32, with a cache
│       ├── sd.c            - SD card driver
│       ├── pipe.c          - Pipes between programs
│       ├── tar.c           - Fills the filesystem from programs.tar at boot
│       └── smp.c           - Multi-core support (spinlocks, core wake)
├── user/                   - Programs that run in user mode
│   ├── start.S             - First code of every program: calls main(), then exit
│   ├── user.h, lib.c       - System calls, printf and other helpers
│   ├── malloc.c            - malloc, calloc, realloc and free
│   ├── math.c              - sin, cos, exp, log, and reading numbers such as 3.14
│   ├── user.ld             - Linker script for programs
│   ├── sh.c                - The shell
│   ├── ls.c, cat.c, write.c, note.c, copy.c, touch.c, rm.c, mkdir.c, rmdir.c
│   ├── grep.c, head.c, sort.c, wc.c, more.c - For the output of other programs
│   ├── info.c, time.c, mem.c, disk.c, cpus.c, top.c - Show what the system is doing
│   ├── mandel.c, bounce.c  - Draw on the screen
│   ├── calc.c              - A calculator
│   ├── repeat.c, together.c, burn.c - Start other programs
│   ├── mv.c, date.c        - Rename files, and show or set the clock
│   └── echo.c, keys.c, sleep.c, hello.c, private.c, fault.c, snoop.c, spin.c, heaptest.c, floattest.c
├── include/
│   ├── uart.h
│   ├── console.h
│   ├── monitor.h
│   ├── timer.h
│   ├── gic.h
│   ├── task.h
│   ├── sync.h
│   ├── memory.h
│   ├── mailbox.h
│   ├── screen.h
│   ├── font.h
│   ├── usb.h
│   ├── usb_host.h
│   ├── usb_net.h
│   ├── ethernet.h         - What a driver for a network adapter offers
│   ├── net.h, net_lock.h, socket.h
│   ├── keyboard.h
│   ├── mmu.h
│   ├── vm.h
│   ├── syscall.h
│   ├── elf.h
│   ├── fs.h
│   ├── fat.h
│   ├── sd.h
│   ├── pipe.h
│   ├── tar.h
│   └── smp.h
├── programs/               - Programs that use the whole C library: ping.c, get.c, tree.c, libctest.c
├── libc/
│   ├── libc.mk             - Gets and builds musl, in libc/build/
│   ├── port/               - What musl needs for this OS. These files go over musl's own
│   ├── patches/            - Corrections from musl's authors since the release, and a faster malloc()
│   └── program.ld          - Linker script for programs with the C library
├── net/
│   ├── lwip.mk             - Gets and builds lwIP, in net/build/
│   ├── port/               - Which parts of it we use, and what it needs from this OS
│   ├── patches/            - A correction in lwIP
│   └── etc/                - /etc/hosts and /etc/services
├── vim/
│   ├── vim.mk              - Gets and builds vim, in vim/build/
│   ├── port/, patches/     - What vim needs for this OS
│   ├── vimrc               - Settings for everyone
│   ├── runtime.txt         - Which of vim's own files to include, such as languages
│   └── copy_runtime.py     - Copies those
├── python/
│   ├── python.mk           - Gets and builds Python, in python/build/
│   ├── port/, patches/     - What Python needs for this OS
│   └── make_library.py     - Puts the standard library in a zip file
├── tools/rpi4os-cc         - GCC for programs with the C library
├── tools/make_sdcard.py    - Makes an empty SD card for QEMU
├── sdcard.img              - That card, with your files (not in git)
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
  1950 MB to use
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
  413 files
Looking for an SD card...
  In /sd: 62 MB free of 62 MB
Looking for USB devices...
  Found 1 keyboard and a network adapter
Asking the network for an address...
  10.0.2.15

Ready!
Type 'help' for commands. Tab completes them, and Up/Down shows earlier ones.

rpi4:/> _
```

Press `Ctrl+A` then `X` in the terminal to exit QEMU.

QEMU also opens a window. That is the screen, and it shows the same text. You can type in the terminal, which is the serial port, or click on the window and type there, which is a USB keyboard.

## Network

`make run` also gives QEMU a USB network adapter. QEMU makes a small network for it, with your computer as the router. The OS asks for an address at boot, and `net` shows it:

```
rpi4:/> net
Adapter       52:54:00:12:34:57
Received      2 frames, 1180 bytes
Sent          3 frames, 742 bytes
Address       10.0.2.15
Network mask  255.255.255.0
Router        10.0.2.2
Name server   10.0.2.3
```

If the adapter is plugged in later, it gets an address then. With `make run`, your computer can't `ping` that address, because the network is inside QEMU.


`ping` and `get` try it out. 10.0.2.2 is your computer:

```
rpi4:/> ping 10.0.2.2
rpi4:/> get http://example.com/
rpi4:/> get http://10.0.2.2:9000/photo.jpg /sd/photo.jpg
```

And this is a web server in the OS. Open http://localhost:8000 in the browser of your computer to see the files in the folder:

```
rpi4:/> cd /sd
rpi4:/sd> python -m http.server
```

* **Only IPv4**, and no encryption, so `https://` doesn't work
* **On a Pi 4**, the driver is for an adapter on the USB-C port, like the [USB keyboard](#usb-keyboard). Together they need a hub. The adapter has to know the standard "CDC Ethernet" (ECM). It hasn't been tried on a real board yet. There is no driver for the Pi's own network port: that is another chip, which QEMU doesn't have. It would have to offer the functions in `include/ethernet.h`
* **Ports** — port 8000 of your computer leads to port 8000 in the OS. If something else uses that on your computer, QEMU doesn't start. Then use another one: `make run PORT=8001`, or `make run PORT=` for none
* **Unplugging** — in QEMU's own console, `device_del` for the network adapter can crash QEMU, if something is on its way at that moment

## The Screen

On a Pi 4, connect the display to the HDMI port next to the USB-C port. The OS uses 1280 x 720 pixels, which is 160 x 45 characters, and the firmware scales that to the display.

To see a program draw, try `mandel` (the Mandelbrot set: move with the arrow keys, zoom with `+` and `-`, stop with `q`) or `bounce`. When it ends, the text is back.

Text can have colors, with the usual escape sequences: `printf("\033[31mred\033[0m")`, or one of 256 with `\033[38;5;208m`. The screen understands most of what programs for xterm use, such as scrolling a part of it. Only ASCII characters can be shown. Others, like é, appear as a box.

## USB Keyboard

`make run` gives QEMU a USB keyboard. It does the same as the serial port, with the arrows, Ctrl+C and so on.

* **On a Pi 4, the driver is for the USB-C port only**, and it hasn't been tried on a real board yet. That port is also the power connector, so you need a USB-C to USB-A adapter for the keyboard, and have to power the board through the 5V and GND pins of the GPIO header. The four big USB ports have another controller, behind PCI Express, that the OS has no driver for yet. QEMU doesn't have that one
* **Layout** — US. The OS only knows which key you press, not what is printed on it. For another layout, change the two tables in `keyboard.c`
* **Which keyboards** — all that know the "boot protocol", which is what a PC's BIOS uses. That is nearly every keyboard. Up to 7 keyboards and hubs together
* **F1 to F12, and Alt** send what they do in xterm, which vim understands

To see what is connected, type `exit` and then `usb`.

## SD Card

Everything in `/sd` is on the SD card and is still there after a reboot. The rest of the filesystem is in RAM.

```
rpi4:/> echo remember this > /sd/note.txt
```

In QEMU, the card is the file `sdcard.img`. The first `make run` makes an empty one of 64MB, and `make clean` leaves it alone. To start again with an empty card, delete the file.

To exchange files with your computer, quit QEMU first: only one of them can use the card at a time. Then, on macOS:

```
open sdcard.img                                  # It appears in Finder as "RPI4 SD"
cp build/rootfs/bin/hello "/Volumes/RPI4 SD/"    # Such as a program
hdiutil detach "/Volumes/RPI4 SD"                # Before the next make run
```

Now `/sd/hello` runs that program.

* **Names** can have 255 characters. One with letters like é appears as its short name, such as `LETTER~1.TXT`. Capitals make no difference, and `" * : < > ? \ |` aren't allowed
* **Sudden power loss** — what a program wrote is on the card when it has ended or closed the file, or else after about a second. Files from before that are safe. What was being written can be cut off, and then some space can stay in use until a computer repairs the card
* **Format** — FAT32 in a normal (MBR) partition. Dates are in UTC (see [The Clock](#the-clock))

## vim

`vim FILE` starts it. `Esc`, then `:wq` and Enter saves and quits, and `:q!` quits without saving. If you don't know vim, type `:Tutor`. `:help` has everything.

* **Your settings** go in `/sd/.vimrc`. That turns off the ones for beginners, such as colors. To keep them, make this its first line: `source $VIMRUNTIME/defaults.vim`
* **Size** — the serial port and the screen on HDMI show the same text, so vim uses what fits on both. With a terminal of 80 x 24 characters, it only uses that part of the screen. It asks the terminal for its size when it starts. If you make the window bigger later, type `:mode`. To use all of the screen, the terminal needs 160 x 45
* **Other programs** — `:!ls`, `:r !date` and filters such as `:%!sort` work. `Ctrl+Z` opens a shell, and `exit` there goes back to vim
* **In QEMU** — `Ctrl+A`, which adds 1 to a number, must be pressed twice in the terminal, because QEMU keeps the first one
* **Ctrl+\\** stops vim right away, like any program. After that, `vim -r FILE` gets back what you hadn't saved
* **Languages** — C, assembly, Python, shell, Make, Markdown and about 50 others have colors. To add one, see `vim/runtime.txt`
* **Not there** — `:terminal` and jobs in the background, because there is no `fork()`. Plugins that use those don't work. There are no Python or Lua scripts either, only vim's own language

## Python

`python` starts the prompt. `exit` and Enter, or `Ctrl+D`, leaves it. `python FILE.py` runs a program, and `python -c "print(6 * 7)"` a line.

```
rpi4:/> vim /sd/hello.py
rpi4:/> python /sd/hello.py
```

* **At the prompt** — the arrow keys edit and go back to earlier lines, `Tab` completes names, and `Ctrl+C` stops what runs. Earlier lines are kept in `/sd/.python_history`
* **Your own modules** — `import` looks in the folder of the program first, and then in `/sd/.local/lib/python3.15/site-packages`. Packages that are only Python work if you copy them there. There is no `pip`, because that needs `https`
* **Other programs** — `subprocess` and `os.system()` work. With `shell=True` you get the shell of this OS
* **asyncio** works, also for starting programs and for the network
* **The network** — `socket`, `urllib`, `http` and `socketserver` work. `python -m http.server` is a web server, see [Network](#network)

What doesn't work:

* **Threads** — `threading` can be imported, but starting a thread gives `RuntimeError: can't start new thread`. So `ThreadPoolExecutor` and `python -m asyncio` don't work, and neither do `multiprocessing` and `os.fork()`. `asyncio.to_thread()` works, but everything else waits until it is done. Servers that would start a thread for each request, such as `ThreadingHTTPServer`, do one after the other
* **Encryption** — there is no `ssl`, so no `https://` and no `pip`. There is no IPv6 either, and no `AF_UNIX` except for `socket.socketpair()`
* **Packages with C code** — programs can't load libraries while they run, so there is no NumPy and no `ctypes`. What Python needs is built into `python` itself (`python/port/Modules/config.c`)
* **Modules that need other libraries** — `sqlite3`, `curses`, `readline`, `bz2`, `lzma`, `compression.zstd`, `tkinter`, `turtle`, IDLE, `venv` and `ensurepip` are left out. `zlib`, `gzip` and `zipfile` are there
* **Files** — no links, permissions or owners. `mmap` can read a file, but not write to it: use `access=mmap.ACCESS_READ` or `ACCESS_COPY`
* **Starting programs** — no `preexec_fn`, `pass_fds` or `user` in `subprocess`, and no `os.spawn...()`. `terminate()` stops a program right away, like `kill()`
* **Timers and signals** — `Ctrl+C` handlers work, `signal.alarm()` and `setitimer()` are not there. `os.kill()` stops another program, whatever the signal is
* **Random numbers** — `random` is fine, but `secrets` and `os.urandom()` are not safe enough for passwords or keys
* **Time zones and languages** — `zoneinfo` needs the `tzdata` package from PyPI, copied as above. `locale` only knows the C and UTF-8 rules

The standard library is one file, `/usr/lib/python315.zip`, and it is compiled. So an error inside of it shows the file and the line number, but not the line itself. `inspect.getsource()` and the debugger only show the source of your own files.

## Shell Commands

The shell is a program itself, `/bin/sh`. The prompt shows the current folder (`rpi4:/path>`). Any other program runs when you type its name: `NAME` is the file `/bin/NAME`, and a name with a `/`, such as `./hello`, is the path of a file.

### Combining Commands

| Example | What it does |
|---------|--------------|
| `ps \| grep spin` | The second program reads what the first one prints. Up to 8 commands |
| `ls > list.txt` | Print to a file instead of the screen. `>>` adds to the end of it |
| `ls nowhere 2> errors.txt` | The same for error messages |
| `ls nowhere > all.txt 2>&1` | Error messages go where the output goes |
| `(date ; ls) > list.txt` | Several commands as if they were one. Another shell runs them, so `cd` in there changes nothing outside |
| `wc < list.txt` | Read a file instead of the keyboard |
| `burn &` | Don't wait for the program. It can't read the keyboard then |
| `mkdir docs ; ls` | One after the other |
| `grep x a.txt && echo yes \|\| echo no` | `&&` goes on if the command went well, `\|\|` if it didn't |
| `rm docs/*.txt` | All names that match. `*` is any text, `?` is one character |
| `echo "two  words" '$?'` | Quotes keep words together. In double quotes, `$` still works |
| `echo \* it\'s` | `\` is a quote for one character |
| `echo $?` | How the last command ended. 0 is good |

### Scripts

A script is a file with commands. `#` starts a comment. `$1` to `$9` are its arguments, and `$#` is how many there are. Run it with `sh FILE ARGUMENTS`, or by its name if its first line is `#!/bin/sh`:

```
rpi4:/> write count
Type the text, and Ctrl+D on an empty line to finish.
> #!/bin/sh
> # How many files are in a folder?
> ls $1 | wc
>
Wrote 55 bytes to count
rpi4:/> ./count /bin
33 lines, 99 words, 736 bytes
```

There are no variables, `if` or loops yet.

### Part of the Shell

| Command | Description |
|---------|-------------|
| `help` | Show all commands |
| `cd [FOLDER]` | Go to a folder, or to `/` |
| `pwd` | Show the current folder |
| `history` | Show the last 16 commands |
| `clear` | Clear the screen |
| `ps` | List all tasks |
| `kill IDS` | End tasks |
| `wait` | Wait for all programs that run in the background |
| `run` | List the programs in `/bin`. `run NAME` is the same as `NAME` |
| `exit` | Leave the shell. From the first one, that leads to the kernel's own console |

### Files and Folders

| Program | Description |
|---------|-------------|
| `ls [FOLDER]` | List what is in a folder |
| `cat FILES` | Show files, or without arguments, its input (Ctrl+D ends what you type) |
| `vim FILE` | The editor. See [vim](#vim) |
| `python [FILE]` | Run a program in Python, or start its prompt. See [Python](#python) |
| `more FILE` | Show a file one screen at a time. Also `help \| more` |
| `grep TEXT [FILES]` | Show the lines that contain a text |
| `head [LINES [FILE]]` | Show the first lines, 10 if you don't say how many |
| `sort [-r] [FILES]` | Show the lines in alphabetical order, or in reverse with `-r` |
| `wc [FILES]` | Count lines, words and bytes |
| `write FILE` | Replace a file with what you type (Ctrl+D ends it), or with its input |
| `note FILE` | Add lines that you type, or its input, to the end of a file |
| `copy FROM TO` | Copy a file |
| `mv FROM TO` | Rename a file or folder, or move it into the folder TO |
| `touch FILES` | Create empty files |
| `tree [FOLDER]` | Show everything in a folder, and in the folders in there |
| `rm PATHS` | Delete files and empty folders |
| `mkdir FOLDERS`, `rmdir FOLDERS` | Create folders, or delete empty ones |

### System

| Program | Description |
|---------|-------------|
| `info` | CPU, cores, memory |
| `time` | How long the system has been on |
| `date [YEAR-MONTH-DAY HOUR:MINUTE]` | Show the date and time, or set them, in UTC |
| `mem` | Memory statistics |
| `disk` | How much room there is on the SD card |
| `cpus` | What each core is doing |
| `top` | Live list of tasks (any key to stop) |
| `sh` | Another shell inside this one, until `exit` |

### Network

| Program | Description |
|---------|-------------|
| `net` | The address, the adapter, and how much it has sent and received |
| `ping [-c COUNT] [-i SECONDS] [-s SIZE] HOST` | See if another computer answers, and how fast |
| `get URL [FILE]` | Download something and show it, or save it in a file |

### To Try

| Program | Description |
|---------|-------------|
| `burn` | 3 programs calculate at the same time |
| `sleep MS` | Sleep, then show how long it really took |
| `echo WORDS` | Print its arguments |
| `keys` | Show the code of each key you press |
| `hello` | Count down |
| `spin` | Loop forever, until Ctrl+C or `kill` |
| `repeat N NAME [ARGS]` | Run a program N times, until it fails |
| `together NAMES` | Run programs at the same time, and tell how each one ended |
| `together private private` | Show that two processes can use the same address |
| `fault`, `snoop` | Break the rules, and get stopped |
| `mandel` | Travel through the Mandelbrot set on the screen |
| `bounce` | Balls on the screen, until you press a key |
| `heaptest [ROUNDS]` | Test `malloc()`, `realloc()` and `free()` with random sizes |
| `calc 'SUM'` | Calculator, such as `calc '2 * (sin(0.5) + 1.25)'`. It knows `+ - * / ( ) pi sqrt sin cos exp log` |
| `libctest` | Test the C library. `libctest network` is only the part for the network. `libctest keys` and `libctest ctrlc` are for the keyboard |
| `floattest [PROGRAMS [SECONDS]]` | Test that programs don't change each other's floating point numbers |

### The Kernel's Own Console

`exit` in the first shell leads here, and `exit` here goes back. You also get here if the shell can't run, for example without `programs.tar`. It is for tests of the kernel's parts, which a program can't do.

| Command | Description |
|---------|-------------|
| `spawn` | 2 tasks that sleep and print (counter + spinner) |
| `mutex` | 3 tasks add to one shared total, protected by a mutex |
| `mutex off` | The same without the mutex, so updates get lost |
| `queue` | One task sends messages to another |
| `memtest` | Test kernel memory |
| `alloc N`, `pgalloc`, `pgfree ADDR` | Allocate N bytes, or allocate or free a 4KB page |
| `mmu` | MMU/cache register dump |
| `usb` | List the USB devices |
| `ps`, `kill ID` | List tasks, or end one |

### Shell Features

* **Up/Down arrows** — browse command history (16 entries)
* **Left/Right, Home, End, Delete** — edit in the middle of the line. Ctrl+A and Ctrl+E are Home and End too, but QEMU keeps the first Ctrl+A for itself, so press it twice there
* **Tab** — complete commands, and names of files and folders
* **Ctrl+C** — cancel input, or stop the program that is running
* **Ctrl+\\** — stop the program that is running, even if it catches Ctrl+C. At the prompt, that is the shell, and the kernel starts a new one
* **Ctrl+U** — clear line
* **Ctrl+L** — clear screen

### Example Session

```
rpi4:/> info
Raspberry Pi 4 Bare Metal OS
CPU: ARM Cortex-A72 (ARMv8-A) x 4 cores
Timer: 62500000 Hz
Scheduler: preemptive round-robin on all cores (100ms quantum)
Max tasks: 16
Memory: 1916 MB free / 1950 MB total
Screen: 1280 x 720 pixels, 160 x 45 characters

rpi4:/> burn
Started 3 tasks in the background (see cpus and top)

rpi4:/> cpus
CORE  STATUS   TICKS     SWITCHES  TASK
0     online   36        33        cpus
1     online   36        22        burn
2     online   36        35        burn
3     online   36        29        burn

rpi4:/> mkdir docs
rpi4:/> cd docs
rpi4:/docs> write hello.txt
Type the text, and Ctrl+D on an empty line to finish.
> Hello from bare metal!
>
Wrote 23 bytes to hello.txt
rpi4:/docs> cat hello.txt
Hello from bare metal!

rpi4:/docs> sleep 60000 &
Started sleep as task 15
rpi4:/docs> ps
ID    PARENT  NAME            STATE    CORE  WAITING FOR
0     0       kernel          waiting  -     program
1     0       card            waiting  -     sleep, 641 ms left
2     0       sh              running  0
15    2       sleep           waiting  -     sleep, 57210 ms left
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
* **Urgent tasks** — a driver's task can be marked as urgent. When its sleep is over and all cores are busy, it interrupts a task for a moment. Only drivers use that, so that no key press is missed
* **Events** — `event_wait()` sleeps until `event_signal()` or for some time. An event counts how often it was signalled, so nothing that happens between looking and sleeping is lost. Interrupt handlers can signal one
* **Mutex** — `mutex_lock()` / `mutex_unlock()`. Waiting tasks get it in the order they asked. A task that is killed while it has a mutex locked keeps running until it unlocks it
* **Message queue** — `msgq_send()` waits while the queue is full, `msgq_receive()` while it is empty
* **Ctrl+C** — while a program has the keyboard, the interrupt handler kills it directly, so it works even if the program never reads a key. If you press it just after Enter, before the shell has started the program, the program is stopped as soon as it is created
* **Serial input** — a key press raises an interrupt (GIC 153). The handler puts the key in a 256-byte message queue, which wakes the program that waits for one. Until then it is asleep and uses no CPU. Any core can take the interrupt, so keys still work if one core is busy printing or has crashed
* **Rule** — never sleep, read a key, lock a mutex or use a message queue while holding a spinlock, including `uart_lock()`. The kernel prints a `BUG` message if a task does

### Processes and User Mode

A process is a task that runs a program in user mode (EL0), with its own page tables. Start one from the shell, or with `spawn()` in a program or `process_create()` with a path in the kernel. Addresses below 512GB are the kernel's, and user mode can't use them. From `PROCESS_BASE` (`0x8000000000`) up, each process has its own memory: code, constants (read-only), variables, a heap that starts empty, and a stack at the very end. That is 64KB, or what the program asks for when it is linked (`-z stack-size=`), up to 64MB.

* **System calls** — a program can't use the serial port or the scheduler itself. It puts a number in `x8` and arguments in `x0`-`x3`, and runs `svc #0`, which enters the kernel. The calls are listed in `include/syscall.h`: `exit`, `write`, `sleep`, `getpid`, `yield`, `open`, `close`, `read`, `read_key`, `spawn`, `wait`, `list_dir`, `remove`, `make_dir`, `change_dir`, `get_dir`, `list_tasks`, `kill`, `catch_ctrl_c`, `system_info`, `make_pipe`, `fd_kind`, `disk_info`, `resize_heap`, `screen_info`, `draw`, `seek`, `path_info`, `fd_info`, `rename`, `resize_file`, `set_file_time`, `copy_fd`, `read_folder`, `get_clock`, `set_clock`, `map_memory`, `unmap_memory`, `fd_ready`, `raw_output`, `text_size`, `on_ctrl_c`, `resume`, `set_environment` and `get_environment`
* **Errors** — a call that fails returns a number below 0 that says why, such as `ERR_NOT_FOUND` (`include/syscall.h` has the list). `error_text()` turns it into text, so programs can say `can't open x: there is no such file or folder`
* **Checked pointers** — the kernel only accepts addresses in the process's own memory (`vm_copy_from_user()`, `vm_copy_to_user()`), so a program can't make the kernel read or change something for it
* **Arguments** — the kernel puts them at the start of the new process's stack, and `main(int argc, char *argv[])` gets them
* **Foreground** — one process at a time has the keyboard: the shell at its prompt, or the program that it waits for. `read(0, ...)` gives it a whole line, which the user can edit first. `read_key()` gives it single keys, and `try_key()` doesn't wait for one
* **Starting programs** — `spawn()` starts one and returns its ID, and `wait()` sleeps until it has ended and tells how: its exit code, a fault, `kill` or Ctrl+C. A process can have 16 programs that it hasn't waited for. They go on if it ends first
* **Lending the keyboard** — with `SPAWN_KEYBOARD`, the new program gets the keyboard until it ends. Ctrl+C then stops both, unless the one that lent it used `SPAWN_SURVIVE`, which is meant for shells
* **Catching Ctrl+C** — after `catch_ctrl_c(1)`, Ctrl+C no longer stops the process while it has the keyboard itself. `read_key()` returns it as key 3, and `read(0, ...)` drops what was typed and returns an empty line. This is for a shell at its prompt. Ctrl+\\ still stops it, in case it hangs
* **Interrupting a program** — a process that catches Ctrl+C may be busy with something else than reading keys. With `on_ctrl_c()`, the kernel then makes it call a function: when the timer or another interrupt stops the program, `tell_about_ctrl_c()` in `task.c` puts its registers away and sends it there. `resume()` puts them back. The C library uses this for `SIGINT`
* **Environment** — up to 32KB of text that a process hands down to everything it starts (`set_environment()`). The kernel doesn't look at it
* **Input and output** — a program reads its input from file 0, and writes to files 1 (output) and 2 (errors). Those are the serial port, unless whoever started it chose others with `spawn_with()`. A program gives them on to those that it starts, and they share the position in the file
* **Pipes** — `make_pipe()` gives two file numbers: what is written to one can be read from the other. It holds 3900 bytes. Writing waits while it is full, and reading while it is empty. Reading ends when nobody has the writing end open any more. If nobody reads, writing fails, and `printf()` then ends the program
* **Jobs** — programs that are connected share the keyboard (`SPAWN_JOIN`), so Ctrl+C stops all of them. The shell gets it back when the last one has ended
* **The shell** — the kernel's own task starts `/bin/sh`, lends it the keyboard and waits until it ends. If the shell ended by itself without an error, it opens the kernel's console, and after anything else it starts the shell again
* **System information** — `system_info()` fills in the uptime, the memory in use and what each core has done
* **Tasks** — `list_tasks()` fills an array with all tasks, and `kill()` ends one. There are no users or permissions: a program can end any task except the kernel's own
* **Folders** — `list_dir()` fills an array with what is in a folder, `make_dir()` creates one, and `remove()` deletes a file or an empty folder
* **Current folder** — each process has its own, where relative paths start. It gets that of whoever started it, and `change_dir()` changes it for that process only. A folder can be deleted while a process is in it. Then nothing can be created there, and `get_dir()` returns `ERR_NOT_FOUND`
* **Files** — `open()` returns a number, from 3 up, that `read()`, `write()` and `close()` take. A process can have 61 open. The kernel closes them when it ends, for whatever reason. A removed file keeps its content until nobody has it open. `seek()` goes to another position, and `/dev/null` and `/dev/tty` work as on Unix
* **Faults** — a process that uses memory it doesn't have, or an instruction reserved for the kernel, is stopped. Everything else keeps running. A fault in the kernel itself still halts that core with a report
* **Two stacks** — the program uses the one in its private memory, the kernel uses `task->stack` while it handles a system call or interrupt
* **Switching** — the scheduler loads the next task's page tables along with its registers. TLB entries are tagged per process (ASID), so nothing has to be flushed
* **Heap** — `resize_heap()` makes it bigger or smaller at its end, in pages of 4KB. A process can't take the last 4MB of RAM, so there is always enough left to run a command
* **More memory** — `map_memory()` gives pages anywhere between the heap and the stack, and `unmap_memory()` gives back any of them. There is an empty page around each piece, so a program that writes past the end is stopped
* **Ending** — private memory and page tables are freed when a process exits, is killed, or faults. If that is more than 1MB, a kernel task, the cleaner, does it, so that no core is kept from other work. Whoever needs that memory waits for it
* **Floating point** — programs can use the 32 registers for that, which SIMD uses too. Each core has only one set, so when it goes from one program to another, the scheduler saves the 528 bytes of the first and loads those of the next (`fp.S`). A new program starts with zeroes. The kernel is compiled with `-mgeneral-regs-only`, so it never touches them, and system calls and interrupts don't have to save them

### Floating Point in Programs

The CPU adds, multiplies, divides and takes square roots. `user/math.c` does the rest with series, and is right up to the last digit or two of the 16 that a `double` has. Angles are in radians.

`printf()` has `%f` and, for example, `%.2f`, up to 20 digits after the point. Every digit is exact. `read_double()` reads a number such as `3.14` or `6.02e23` from a text. `long double` doesn't work, because the CPU has no instructions for it.

SIMD works on several numbers at once. GCC uses it by itself for some loops, and you can with its vector types:

```
typedef float four_t __attribute__((vector_size(16)));
four_t a = { 1, 2, 3, 4 }, b = a * a;       // 4 multiplications in one instruction
```

### The Screen's Memory

The firmware gives the kernel a framebuffer: memory with one number, `0xRRGGBB`, for each pixel. What is written there appears on the display.

* **Text** — every character for the serial port also goes to `screen.c`. That only notes which character is where, because interrupts are off at that moment. A kernel task draws what has changed, up to 50 times per second. So a lot of output doesn't have to wait for the drawing
* **Two pages** — a program such as vim uses the second one (`\033[?1049h`), and the first one is still there when it ends. If the terminal on the serial port is smaller than the screen, `text_size()` makes the second page that small too, because what scrolls in one must also scroll in the other
* **Pictures** — a program prepares pixels in its own memory, and `draw()` copies them to a part of the screen. Only a program in the foreground can do that. The text it prints meanwhile isn't lost: it appears when the program ends or calls `draw(0)`
* **Cache** — the graphics processor doesn't see what is in the cores' caches, so this memory is mapped as not cacheable
* **Kernel faults** — the report also appears on the screen

### USB

Three parts work on top of each other:

1. **dwc2.c** makes the controller send and receive packets. It copies the data from and to RAM by itself. `usb_host.h` lists what it offers, and another controller's driver would have to offer the same
2. **usb.c** finds out what is connected, gives each device an address, and does the same for what is behind a hub. It switches on hubs and keyboards, and leaves everything else alone
3. **keyboard.c** gets a list of the keys that are down, and compares it with the one before. What is new becomes a character. It goes through the same queue as a byte from the serial port, so the rest of the OS sees no difference

4. **usb_net.c** sends and receives network frames. It has a ring of 64 buffers for each direction, which the controller reads and writes directly. Other parts of the OS use it through `ethernet.h`

A kernel task does this. It asks the keyboards for news 100 times per second, because USB devices can't speak up by themselves. For frames that would be too slow, so there the controller asks the adapter all the time, and raises an interrupt (GIC 105) when a frame has arrived or is sent.

QEMU only sends 250KB per second if a frame goes in a transfer of its real size. So for QEMU's adapter, the driver makes frames a little longer than they should be, which is 40 times faster.

### The Network

[lwIP](https://savannah.nongnu.org/projects/lwip/) 2.2.1 (BSD license) does what every system on the internet does in the same way: ARP, IP, ICMP, UDP, TCP and DHCP. It is a part of the kernel. Its memory is 4MB that it gets at boot.

* **One lock** — lwIP is made for one thread. `net_lock()` is a mutex, and everything that uses lwIP is between that and `net_unlock()`
* **The "net" task** — takes the frames that `ethernet.h` has, gives them to lwIP, and lets it do what is due, such as sending something again. It is an urgent task, so `ping` gets an answer within milliseconds even if all cores are busy
* **Names** — the servers that turn names into addresses come from DHCP too. They are written to `/etc/resolv.conf`, where C libraries look for them
* **Sockets** — `socket.c` keeps what arrives until the program reads it. For TCP that is a ring of 64KB, and the other side only sends as much as there is room. The program has a number for a socket, like for a file or a pipe
* **System calls** — those for sockets never wait. They return `ERR_WAIT`, and `wait_change()` sleeps until something has happened to a pipe, a socket or the keyboard. The C library makes `recv()`, `select()`, `poll()` and so on out of that, in `libc/port/src/rpi4os/socket.c`
* **Ending** — if a program ends or is stopped, lwIP still sends what the program has written, and then closes the connection

### The SD Card

Three parts work on top of each other:

1. **sd.c** gives the card commands to read and write sectors of 512 bytes. On the Pi 4 the card is connected to the EMMC2 controller, in QEMU to EMMC1
2. **fat.c** finds files in those sectors. It has a cache of 128 sectors, and collects changes there. It writes them in a safe order: first content, then the table of clusters, then folders. So nothing on the card leads to something that isn't there yet
3. **fs.c** connects it to the rest: `open()`, `read()`, `list_dir()` and the others work the same in `/sd`

The kernel's task `card` writes changes to the card every second, for programs that run long or were killed. If the card can't be written any more, `/sd` stops working until the next boot, so that it can't get worse.

### The Clock

The Pi has no clock that runs while it is off. So the OS has to get the time from somewhere at boot:

* **QEMU** — `make run` puts your computer's time in memory, and the kernel finds it there
* **A real Pi** — the clock starts at the time when the newest program in `programs.tar` was built. `date 2027-01-31 18:30` sets it

Times are in UTC, also on the SD card, where other computers expect local time.

### malloc

`malloc()` is part of each program that uses it (`user/malloc.c`), not of the kernel. It gets memory from the kernel in pieces of 64KB or more, and divides that into blocks:

* **Blocks** — each has a 16-byte header with its size and that of the block before it. A block that is freed is joined with free neighbors, so memory doesn't fall apart into small pieces
* **Lists** — free blocks are in lists by size, so finding one takes about the same time however many there are
* **Giving back** — if 1MB or more is free at the end of the heap, the kernel gets it back. Free memory before that stays with the program until it ends
* **Mistakes** — freeing something twice, or writing past the end of a block, is usually noticed by the next `free()` of it, which then ends the program with a message

### Loading a Program

Except for `/sd`, the filesystem is in RAM and starts empty. `make` puts the programs in `programs.tar`, which QEMU (or the Pi's firmware) loads at `0x08000000`, next to the kernel. At boot, `tar.c` copies its files into the filesystem.

To run `NAME`, the kernel reads `/bin/NAME`, an ELF file as the linker wrote it. `elf.c` checks it, gives the process memory for each segment in the file with the right permissions, and copies the segments there:

* **Code** — can be read and run
* **Constants** — can only be read
* **Variables** — can be read and written. Those that start at zero aren't in the file, only their size

The file isn't trusted: a broken one, or one for another processor, gives an error. Programs have to be linked at a fixed address in private memory (`user/user.ld` does that), without shared libraries.

### The C Library

There are two libraries for programs. The one in `user/` is small and made for this OS. The other one is [musl](https://musl.libc.org) 1.2.6 (MIT license), a complete C library with everything that C programs for Unix expect: `stdio.h`, `math.h`, `time.h`, `regex.h`, `termios.h`, `dirent.h`, `sys/socket.h` and so on.

musl is made for Linux. Every time it wants something from the kernel, it uses a Linux system call. Here that is a function, `__rpi4os_syscall()` in `libc/port/src/rpi4os/syscall.c`. It does the same thing with the system calls of this OS. So the kernel knows nothing about Linux.

**Your own program** — put `NAME.c` in `programs/`, then `make run`, and type `NAME`.

**An existing program** — build it with `tools/rpi4os-cc`, which takes the same options as GCC, and copy it to the SD card (see [SD Card](#sd-card)):

```
tools/rpi4os-cc hello.c -o hello
CC=/path/to/tools/rpi4os-cc ./configure --host=aarch64-elf      # If it comes with a configure script
```

The stack is 1MB, and `-Wl,-z,stack-size=BYTES` changes that. `rpi4os.h` has the system calls that only this OS has, such as `SYS_DRAW`. In the code, `__rpi4os__` is defined.

What is different from Linux:

* **Starting programs** — `posix_spawn()`, `system()` and `popen()` work. `fork()` doesn't. `exec...()` starts the new program, waits for it and ends with the same exit code. `system()` uses the shell of this OS, which has no variables, `if` or loops
* **Environment** — what the shell starts always has the same variables: `PATH`, `HOME`, `TERM` and `TMPDIR`. A program can change its own, and what it starts gets those, also if there is a shell in between
* **Signals** — a program can send them to itself, and handle Ctrl+C as `SIGINT`. That also works while the program only calculates. Ctrl+\\ always stops it
* **Terminal** — `tcsetattr()` works, also for single keys without echo. The size of the window is what both the terminal on the serial port and the screen on HDMI have room for. The library asks the terminal where its cursor is after moving it far away. `TERM` is `xterm-256color`
* **Network** — sockets for TCP, UDP and `ping`, only with IPv4. `getaddrinfo()` asks `/etc/hosts` and then the name server
* **Not there** — threads, links, users, permissions and shared libraries. Functions for them return an error
* **Timers and signals** — `Ctrl+C` handlers work, `signal.alarm()` and `setitimer()` are not there. `os.kill()` stops another program, whatever the signal is
* **Random numbers** — `getrandom()` uses the clock. That is enough for games, but not for passwords

### Adding a Program

With the C library, see above. With the small one:

1. Write `user/NAME.c` with a `main()`, with or without `argc` and `argv`. It can use what is in `user/user.h`, including `malloc()`
2. `make run`, then type `NAME` in the shell

### Memory Layout

| Address Range | Size | Description |
|---------------|------|-------------|
| `0x00000000 - 0x0007FFFF` | 512KB | Firmware / spin table |
| `0x00080000+` | ~1MB | Kernel code + data + BSS + stack |
| after the kernel | 32KB per GB of RAM | Bitmap of the page allocator |
| up to `~0x3B400000` | ~930MB | Page allocator + heap. The firmware says where it ends |
| `0x08000000` | up to 32MB | `programs.tar`, read once at boot, and the time from QEMU at the end. Not handed out |
| `~0x3B400000 - 0x3FFFFFFF` | ~76MB | The graphics processor's, with the screen in it |
| `0x40000000 - 0xFBFFFFFF` | up to 3GB | Page allocator, on boards with 2GB or more |
| `0x100000000 - 0x1FFFFFFFF` | 4GB | Page allocator, on boards with 8GB |
| `0x8000000000+` | — | Private memory, different in each process |
| `0xFC000000 - 0xFFFFFFFF` | 64MB | Device memory (MMIO) |
| `0xFE000000` | — | BCM2711 peripherals (UART, GPIO) |
| `0xFF800000` | — | ARM Local Peripherals (timer routing) |
| `0xFF840000` | — | GIC-400 (distributor + CPU interface) |

### MMU Configuration

* 4KB granule, 48-bit virtual address space
* 2MB and 1GB block descriptors for the kernel (16KB of page tables), 4KB pages for process memory
* RAM: Normal memory, write-back cacheable, inner shareable
* Screen: Normal memory, not cacheable
* Devices: Device-nGnRnE, outer shareable
* Identity mapped (VA == PA)

## Technical Details

* **Architecture**: ARMv8-A (AArch64)
* **CPU**: Cortex-A72 × 4 cores
* **Execution Level**: EL1 for the kernel (drops from EL2 at boot), EL0 for programs
* **UART**: PL011, 115200 baud, 8N1
* **Screen**: 1280 x 720, 32 bits per pixel. The font is [Spleen](https://github.com/fcambus/spleen) 8x16 (BSD license, in `font.c`)
* **Timer**: ARM Generic Timer (CNTP), 62.5 MHz
* **Scheduler**: Preemptive round-robin, 100ms quantum, max 16 tasks
* **Memory**: all RAM of the board (QEMU has 2GB), 4KB pages, 256KB kmalloc heap
* **Filesystem**: In-memory ramfs, 256 files and folders, up to 64MB per file. That is also the limit for a program, wherever it is
* **SD card**: FAT32, up to 4GB per file, 25 MHz with 4 data lines, no DMA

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
