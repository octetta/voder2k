CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra

vt_emu: vt_emu.c vendor/srr/src/srr_wire.c vendor/udpsk/udpsk.h vendor/wssk/wssk.h vendor/sk_scope_ipc/sk_scope_ipc.h
	$(CC) $(CFLAGS) -I.. -Ivendor/srr/include -Ivendor/udpsk -Ivendor/wssk -Ivendor/sk_scope_ipc vt_emu.c vendor/srr/src/srr_wire.c -o vt_emu -lm -lpthread -ldl

clean:
	rm -f vt_emu
