ARCH              = arm64
TARGET            = aarch64-linux-gnu
CC                = clang
CFLAGS            = --target=$(TARGET)
OBJCOPY           = llvm-objcopy

# Where BootShim.S copies the "XNUP" payload appended after the FD. It looks for
# the magic at FD_BASE + FD_SIZE and jumps there; without PAYLOAD_BASE the copy
# is compiled out and a combined shim+FD+payload image boots the FD alone.
# build_uefi.py's `make` only passes REQUIRES_KERNEL_HEADER / FD_BASE / FD_SIZE,
# so the address is defaulted here (hotdogb's 80 MB reservation 0xEF000000..0xF4000000, see README).
PAYLOAD_BASE     ?= 0xEF000000

all: BootShim.elf BootShim.bin

BootShim.bin: BootShim.elf
	$(OBJCOPY) -O binary $< $@

BootShim.elf: BootShim.S
	$(CC) ${CFLAGS} -c $< -o $@ -DREQUIRES_KERNEL_HEADER=$(REQUIRES_KERNEL_HEADER) -DFD_BASE=$(FD_BASE) -DFD_SIZE=$(FD_SIZE) -DPAYLOAD_BASE=$(PAYLOAD_BASE)

BootShim.S:
