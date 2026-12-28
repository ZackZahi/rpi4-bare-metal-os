# Makefile for Raspberry Pi 4 Bare Metal OS

ARMGNU ?= aarch64-elf

SRC_DIR = src
DRIVER_DIR = $(SRC_DIR)/drivers
INC_DIR = include
BUILD_DIR = build

CFLAGS = -Wall -O2 -ffreestanding -nostdinc -nostdlib -nostartfiles -mcpu=cortex-a72 -mgeneral-regs-only -mstrict-align -I$(INC_DIR)
ASMFLAGS =

OBJS = $(BUILD_DIR)/boot.o \
       $(BUILD_DIR)/vectors.o \
       $(BUILD_DIR)/kernel.o \
       $(BUILD_DIR)/uart.o \
       $(BUILD_DIR)/timer.o \
       $(BUILD_DIR)/gic.o \
       $(BUILD_DIR)/task.o \
       $(BUILD_DIR)/sync.o \
       $(BUILD_DIR)/memory.o \
       $(BUILD_DIR)/mmu.o \
       $(BUILD_DIR)/vm.o \
       $(BUILD_DIR)/syscall.o \
       $(BUILD_DIR)/programs.o \
       $(BUILD_DIR)/fs.o \
       $(BUILD_DIR)/smp.o \
       $(BUILD_DIR)/smp_entry.o

# Programs that run in user mode. Each is linked on its own and then put in the
# kernel image by src/programs.S.
USER_DIR = user
USER_BUILD = $(BUILD_DIR)/user
USER_PROGRAMS = hello private fault snoop spin
USER_BINS = $(USER_PROGRAMS:%=$(USER_BUILD)/%.bin)

TARGET = kernel8.img
ELF = kernel8.elf

all: $(BUILD_DIR) $(TARGET)

$(BUILD_DIR) $(USER_BUILD):
	mkdir -p $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(DRIVER_DIR)/%.c | $(BUILD_DIR)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.S | $(BUILD_DIR)
	$(ARMGNU)-gcc $(ASMFLAGS) -c $< -o $@

$(USER_BUILD)/%.o: $(USER_DIR)/%.c | $(USER_BUILD)
	$(ARMGNU)-gcc $(CFLAGS) -c $< -o $@

$(USER_BUILD)/%.o: $(USER_DIR)/%.S | $(USER_BUILD)
	$(ARMGNU)-gcc $(ASMFLAGS) -I$(INC_DIR) -c $< -o $@

$(USER_BUILD)/%.elf: $(USER_BUILD)/%.o $(USER_BUILD)/start.o $(USER_BUILD)/lib.o $(USER_DIR)/user.ld
	$(ARMGNU)-ld -z max-page-size=4096 -T $(USER_DIR)/user.ld -o $@ $(filter %.o,$^)

$(USER_BUILD)/%.bin: $(USER_BUILD)/%.elf
	$(ARMGNU)-objcopy $< -O binary $@

# Keep the .elf files, which have the symbols for debugging
.SECONDARY:

$(BUILD_DIR)/programs.o: $(USER_BINS)

$(ELF): $(OBJS) linker.ld
	$(ARMGNU)-ld -T linker.ld -o $(ELF) $(OBJS)

$(TARGET): $(ELF)
	$(ARMGNU)-objcopy $(ELF) -O binary $(TARGET)

run: $(TARGET)
	qemu-system-aarch64 \
		-M raspi4b \
		-smp 4 \
		-kernel $(TARGET) \
		-serial stdio

debug: $(TARGET)
	qemu-system-aarch64 \
		-M raspi4b \
		-smp 4 \
		-kernel $(TARGET) \
		-serial stdio \
		-S -s

clean:
	rm -rf $(BUILD_DIR) *.elf *.img

.PHONY: all clean run debug
