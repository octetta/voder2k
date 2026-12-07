CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LIBS ?= -lm -lpthread -ldl
VERSION ?= $(shell cat VERSION 2>/dev/null || echo 0.1.13)

PORT ?= 8889
SCOPE_NAME ?= voder2k-scope
SKOPE ?= ../skope2/build/skope
SKOPE_EXTRA ?= skred-scope:0

.PHONY: default help all emu run-emu scope scope-both version clean

default: help

help:
	@echo "voder2k / VocalTract Build Targets (v$(VERSION)):"
	@echo "  make help        - Show this list of targets (default)"
	@echo "  make all         - Build bridge/vt_emu, vt_demo, and talk_demo"
	@echo "  make emu         - Build bridge/vt_emu SRR UDP server"
	@echo "  make run-emu     - Run vt_emu on UDP :$(PORT) (scope=$(SCOPE_NAME))"
	@echo "  make scope       - Launch vt_emu + skope2 watching $(SCOPE_NAME)"
	@echo "  make scope-both  - Launch vt_emu + skope2 watching $(SKOPE_EXTRA) and $(SCOPE_NAME)"
	@echo "  make version     - Print voder2k and vendored component versions"
	@echo "  make clean       - Remove built binaries"

all: emu vt_demo talk_demo

emu:
	$(MAKE) -C bridge

vt_demo: vt_demo.c vocaltract.h miniaudio.h
	$(CC) $(CFLAGS) vt_demo.c -o vt_demo $(LIBS)

talk_demo: talk_demo.c talk.h vocaltract.h miniaudio.h
	$(CC) $(CFLAGS) talk_demo.c -o talk_demo $(LIBS)

run-emu: emu
	./bridge/vt_emu --port $(PORT) --scope $(SCOPE_NAME)

scope: emu
	@test -x "$(SKOPE)" || { echo "skope binary not found at $(SKOPE) (run: make -C ../skope2 build)"; exit 1; }
	@./bridge/vt_emu --port $(PORT) --scope $(SCOPE_NAME) & \
	  PID=$$!; \
	  trap 'kill $$PID 2>/dev/null || true' EXIT INT TERM; \
	  sleep 0.2; \
	  $(SKOPE) $(SCOPE_NAME)

scope-both: emu
	@test -x "$(SKOPE)" || { echo "skope binary not found at $(SKOPE) (run: make -C ../skope2 build)"; exit 1; }
	@./bridge/vt_emu --port $(PORT) --scope $(SCOPE_NAME) & \
	  PID=$$!; \
	  trap 'kill $$PID 2>/dev/null || true' EXIT INT TERM; \
	  sleep 0.2; \
	  $(SKOPE) $(SKOPE_EXTRA) $(SCOPE_NAME)

version:
	@echo "voder2k: $(VERSION)"
	@echo "sk_scope_ipc: $$(cat bridge/vendor/sk_scope_ipc/VERSION 2>/dev/null || echo unknown)"
	@echo "udpsk: $$(cat bridge/vendor/udpsk/VERSION 2>/dev/null || echo unknown)"
	@echo "wssk: $$(cat bridge/vendor/wssk/VERSION 2>/dev/null || echo unknown)"
	@echo "srr: $$(cat bridge/vendor/srr/VERSION 2>/dev/null || echo unknown)"

clean:
	rm -f vt_demo talk_demo
	$(MAKE) -C bridge clean
