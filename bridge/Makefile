CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra

vt_emu: vt_emu.c vendor/srr/src/srr_wire.c
	$(CC) $(CFLAGS) -I.. -Ivendor/srr/include vt_emu.c vendor/srr/src/srr_wire.c -o vt_emu -lm -lpthread -ldl

clean:
	rm -f vt_emu
