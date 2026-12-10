LLVM_BIN := /home/ubuntu/toolchains/llvm-18/usr/lib/llvm-18/bin
BASE     := 0x46000000

guest.bin: guest.elf
	$(LLVM_BIN)/llvm-objcopy -O binary $< $@

guest.elf: guest.o
	$(LLVM_BIN)/ld.lld -Ttext=$(BASE) -o $@ $<

guest.o: guest.S
	$(LLVM_BIN)/clang --target=aarch64 -ffreestanding -nostdlib -c -o $@ $<

clean:
	rm -f guest.bin guest.elf guest.o

.PHONY: clean
