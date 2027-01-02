# Makefile for Raspberry Pi 4 Bare Metal OS

ARMGNU ?= aarch64-elf

SRC_DIR = src
DRIVER_DIR = $(SRC_DIR)/drivers
INC_DIR = include
BUILD_DIR = build

CFLAGS = -Wall -O2 -ffreestanding -nostdinc -nostdlib -nostartfiles -mcpu=cortex-a72 -mstrict-align -I$(INC_DIR)

# Only programs use floating point. The kernel must not touch those registers, because
# it doesn't save them when it interrupts a program (see src/fp.S).
KERNEL_CFLAGS = $(CFLAGS) -mgeneral-regs-only

# For programs: sqrt() is just the CPU's instruction
USER_CFLAGS = $(CFLAGS) -fno-math-errno

ASMFLAGS =

OBJS = $(BUILD_DIR)/boot.o \
       $(BUILD_DIR)/vectors.o \
       $(BUILD_DIR)/fp.o \
       $(BUILD_DIR)/kernel.o \
       $(BUILD_DIR)/monitor.o \
       $(BUILD_DIR)/uart.o \
       $(BUILD_DIR)/console.o \
       $(BUILD_DIR)/timer.o \
       $(BUILD_DIR)/gic.o \
       $(BUILD_DIR)/task.o \
       $(BUILD_DIR)/sync.o \
       $(BUILD_DIR)/memory.o \
       $(BUILD_DIR)/mailbox.o \
       $(BUILD_DIR)/screen.o \
       $(BUILD_DIR)/usb.o \
       $(BUILD_DIR)/usb_net.o \
       $(BUILD_DIR)/dwc2.o \
       $(BUILD_DIR)/keyboard.o \
       $(BUILD_DIR)/font.o \
       $(BUILD_DIR)/mmu.o \
       $(BUILD_DIR)/vm.o \
       $(BUILD_DIR)/syscall.o \
       $(BUILD_DIR)/elf.o \
       $(BUILD_DIR)/tar.o \
       $(BUILD_DIR)/fs.o \
       $(BUILD_DIR)/fat.o \
       $(BUILD_DIR)/sd.o \
       $(BUILD_DIR)/pipe.o \
       $(BUILD_DIR)/smp.o \
       $(BUILD_DIR)/smp_entry.o

# The network (see net/lwip.mk). The first time, `make` has to download the library for it.
# `make NETWORK=no` leaves it out.
NETWORK = yes
.DEFAULT_GOAL = all
include net/lwip.mk
ifeq ($(NETWORK),yes)
OBJS += $(NET_OBJS) $(LWIP_OBJS)
else
OBJS += $(BUILD_DIR)/net_none.o
endif

# Programs that run in user mode: every .c file in user/, except the library. A program
# only gets those parts of the library that it uses, so one without malloc() stays small.
# Each is linked on its own. They go in programs.tar, not in the kernel: it is
# loaded next to the kernel, which unpacks it into its filesystem (tar.h).
USER_DIR = user
USER_BUILD = $(BUILD_DIR)/user
USER_LIB = lib malloc math
USER_PROGRAMS = $(filter-out $(USER_LIB),$(patsubst $(USER_DIR)/%.c,%,$(wildcard $(USER_DIR)/*.c)))
USER_ELFS = $(USER_PROGRAMS:%=$(USER_BUILD)/%.elf)

# Programs with the whole C library (see libc/libc.mk): every .c file in programs/. The first
# time, `make` has to download that library. `make C_LIBRARY=no` leaves these out.
C_LIBRARY = yes
include libc/libc.mk

C_DIR = programs
C_BUILD = $(BUILD_DIR)/programs
ifeq ($(C_LIBRARY),yes)
C_PROGRAMS = $(patsubst $(C_DIR)/%.c,%,$(wildcard $(C_DIR)/*.c))
endif
C_ELFS = $(C_PROGRAMS:%=$(C_BUILD)/%.elf)

# The editor (see vim/vim.mk). `make VIM=no` leaves it out.
VIM = $(C_LIBRARY)
include vim/vim.mk
ifeq ($(VIM),yes)
VIM_NEEDED = $(VIM_ELF) $(VIM_FILES)/vimrc
endif

# Python (see python/python.mk). `make PYTHON=no` leaves it out.
PYTHON = $(C_LIBRARY)
include python/python.mk
ifeq ($(PYTHON),yes)
PYTHON_NEEDED = $(PYTHON_ELF) $(PYTHON_ZIP)
endif

PROGRAMS_TAR = programs.tar
PROGRAMS_TAR_ADDR = 0x08000000
ROOTFS = $(BUILD_DIR)/rootfs

TARGET = kernel8.img
ELF = kernel8.elf

all: $(BUILD_DIR) $(TARGET) $(PROGRAMS_TAR)

$(BUILD_DIR) $(USER_BUILD) $(C_BUILD):
	mkdir -p $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(ARMGNU)-gcc $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(DRIVER_DIR)/%.c | $(BUILD_DIR)
	$(ARMGNU)-gcc $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.S | $(BUILD_DIR)
	$(ARMGNU)-gcc $(ASMFLAGS) -c $< -o $@

$(NET_OBJS): $(BUILD_DIR)/%.o: $(DRIVER_DIR)/%.c $(LWIP_READY) $(LWIP_PORT) | $(BUILD_DIR)
	$(ARMGNU)-gcc $(KERNEL_CFLAGS) $(LWIP_INCLUDES) -c $< -o $@

$(USER_BUILD)/%.o: $(USER_DIR)/%.c | $(USER_BUILD)
	$(ARMGNU)-gcc $(USER_CFLAGS) -c $< -o $@

$(USER_BUILD)/%.o: $(USER_DIR)/%.S | $(USER_BUILD)
	$(ARMGNU)-gcc $(ASMFLAGS) -I$(INC_DIR) -c $< -o $@

$(USER_BUILD)/lib.a: $(USER_LIB:%=$(USER_BUILD)/%.o)
	rm -f $@
	$(ARMGNU)-ar rcs $@ $^

$(USER_BUILD)/%.elf: $(USER_BUILD)/%.o $(USER_BUILD)/start.o $(USER_BUILD)/lib.a $(USER_DIR)/user.ld
	$(ARMGNU)-ld -z max-page-size=4096 -T $(USER_DIR)/user.ld -o $@ $(filter %.o %.a,$^)

$(C_ELFS): $(C_BUILD)/%.elf: $(C_DIR)/%.c $(LIBC) libc/program.ld tools/rpi4os-cc | $(C_BUILD)
	ARMGNU=$(ARMGNU) tools/rpi4os-cc -Wall -O2 $< -o $@

# The .elf files in build/user and build/programs have the symbols for debugging. The copies in the
# archive don't. COPYFILE_DISABLE keeps macOS from adding files of its own.
$(PROGRAMS_TAR): $(USER_ELFS) $(C_ELFS) $(VIM_NEEDED) $(PYTHON_NEEDED)
	rm -rf $(ROOTFS)
	mkdir -p $(ROOTFS)/bin
	for p in $(USER_ELFS) $(C_ELFS) $(filter %.elf,$(VIM_NEEDED) $(PYTHON_NEEDED)); do \
		$(ARMGNU)-strip -o $(ROOTFS)/bin/$$(basename $$p .elf) $$p || exit 1; \
	done
	mkdir -p $(ROOTFS)/etc
	echo "root:x:0:0:root:/sd:/bin/sh" > $(ROOTFS)/etc/passwd
	echo "root:x:0:" > $(ROOTFS)/etc/group
	cp net/etc/hosts net/etc/services $(ROOTFS)/etc/
ifneq ($(VIM_NEEDED),)
	mkdir -p $(ROOTFS)/usr/share
	cp -Rp $(VIM_FILES) $(ROOTFS)/usr/share/vim
endif
ifneq ($(PYTHON_NEEDED),)
	mkdir -p $(ROOTFS)/usr/lib/python$(PYTHON_SHORT)/lib-dynload
	cp $(PYTHON_ZIP) $(ROOTFS)/usr/lib/
	cp $(PYTHON_SRC)/Lib/os.py $(PYTHON_SRC)/LICENSE $(ROOTFS)/usr/lib/python$(PYTHON_SHORT)/
endif
	COPYFILE_DISABLE=1 tar --format=ustar -cf $@ -C $(ROOTFS) $$(ls $(ROOTFS))

# Keep the .o files of the programs too
.SECONDARY: $(USER_ELFS:.elf=.o) $(USER_BUILD)/start.o

$(ELF): $(OBJS) linker.ld
	$(ARMGNU)-ld -T linker.ld -o $(ELF) $(OBJS)

$(TARGET): $(ELF)
	$(ARMGNU)-objcopy $(ELF) -O binary $(TARGET)

# The SD card for QEMU. It is only made if it isn't there, and `make clean` leaves it
# alone, because it has your files.
SDCARD = sdcard.img
USE_SDCARD = -drive file=$(SDCARD),if=sd,format=raw

$(SDCARD):
	python3 tools/make_sdcard.py $@

# What you type in QEMU's window goes to this keyboard
USE_KEYBOARD = -device usb-kbd

# A USB network adapter. QEMU plays a small network behind it, with the way to the internet. A
# connection to port 8000 of your computer goes to port 8000 of the OS. If something else uses that
# port already, `make run PORT=8001` takes that one on your computer, and `make run PORT=` none.
PORT = 8000
USE_NETWORK = -netdev user,id=net$(if $(PORT),$(comma)hostfwd=tcp:127.0.0.1:$(PORT)-:8000) \
	-device usb-net,netdev=net
comma = ,

LOAD_PROGRAMS = -device loader,file=$(PROGRAMS_TAR),addr=$(PROGRAMS_TAR_ADDR),force-raw=on

# The Pi has no clock that knows the date, so tell the kernel (see include/tar.h)
SET_DATE = -device loader,addr=0x09FFFFF8,data=0x54494D45$$(printf %08x $$(date +%s)),data-len=8

# With "mon:", Ctrl+C goes to the OS. Without it, that would end QEMU, which now
# takes Ctrl+A and then X.
run: $(TARGET) $(PROGRAMS_TAR) $(SDCARD)
	qemu-system-aarch64 \
		-M raspi4b \
		-smp 4 \
		-kernel $(TARGET) \
		$(LOAD_PROGRAMS) \
		$(SET_DATE) \
		$(USE_SDCARD) \
		$(USE_KEYBOARD) \
		$(USE_NETWORK) \
		-serial mon:stdio

debug: $(TARGET) $(PROGRAMS_TAR) $(SDCARD)
	qemu-system-aarch64 \
		-M raspi4b \
		-smp 4 \
		-kernel $(TARGET) \
		$(LOAD_PROGRAMS) \
		$(SET_DATE) \
		$(USE_SDCARD) \
		$(USE_KEYBOARD) \
		$(USE_NETWORK) \
		-serial mon:stdio \
		-S -s

clean:
	rm -rf $(BUILD_DIR) $(ELF) $(TARGET) $(PROGRAMS_TAR)

.PHONY: all clean run debug
