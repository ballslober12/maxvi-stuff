CROSS   ?= mips-linux-gnu-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
OBJDUMP := $(CROSS)objdump
SIZE    := $(CROSS)size

CFLAGS  := -EL -march=mips1 -mabi=32 -mno-abicalls -fno-pic -fno-pie -no-pie -G0 \
           -Os -ffreestanding -fno-builtin -nostdlib -msoft-float \
           -Iminikernel -Wall -Wextra -Wno-unused-parameter
LDFLAGS := -EL -static -no-pie -nostdlib -T boot/link.ld -Wl,--build-id=none -Wl,-Map=build/minikernel.map

BUILD := build
OBJS  := $(BUILD)/start.o $(BUILD)/kmain.o $(BUILD)/fbcon.o $(BUILD)/shell.o $(BUILD)/remote.o $(BUILD)/vectors.o

all: $(BUILD)/minikernel.bin check

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/start.o: boot/start.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kmain.o: minikernel/kmain.c minikernel/font8x8.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/fbcon.o: minikernel/fbcon.c minikernel/font8x8.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/shell.o: minikernel/shell.c minikernel/platform.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/remote.o: minikernel/remote.c minikernel/platform.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/vectors.o: minikernel/vectors.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/minikernel.elf: $(OBJS) boot/link.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@
	$(SIZE) $@

$(BUILD)/minikernel.bin: $(BUILD)/minikernel.elf
	$(OBJCOPY) -O binary $< $@
	@ls -l $@

# I-cache invalidating trampoline (stable address 0x02580000)
$(BUILD)/tramp.elf: boot/tramp.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $(BUILD)/tramp.o
	$(CC) -EL -static -nostdlib -Ttext=0x02580000 -Wl,--build-id=none -e _start \
	    $(BUILD)/tramp.o -o $@

$(BUILD)/tramp.bin: $(BUILD)/tramp.elf
	$(OBJCOPY) -O binary -j .text $< $@
	@ls -l $@

# This core does not implement MOVN/MOVZ; a reserved-instruction exception
# resets the phone.  Fail the build if the compiler ever emits one.
check: $(BUILD)/minikernel.elf
	@if $(OBJDUMP) -d $< -M regnames | grep -qE '\b(movn|movz|mul|madd|maddu|msub|msubu|clz|clo|ext|ins|seb|seh|wsbh|rotr|rotrv|sync|pref|cache|rdhwr)\b'; then \
	    echo "ERROR: post-MIPS-I instruction generated (unsupported by this core)"; \
	    $(OBJDUMP) -d $< -M regnames | grep -nE '\b(movn|movz|mul|madd|maddu|msub|msubu|clz|clo|ext|ins|seb|seh|wsbh|rotr|rotrv|sync|pref|cache|rdhwr)\b'; \
	    exit 1; \
	fi
	@echo "check: image uses only MIPS-I instructions"

clean:
	rm -rf $(BUILD)

.PHONY: all clean
