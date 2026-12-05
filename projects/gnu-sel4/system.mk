#
# GNU/seL4 Cloud-Dev build rules (copied to build/Makefile and run there, in Docker).
# Input variables: MICROKIT_SDK MICROKIT_BOARD MICROKIT_CONFIG SDDF POSIX BUILD_DIR DEPS
#
# SPDX-License-Identifier: BSD-2-Clause
SUPPORTED_BOARDS := x86_64_generic qemu_virt_aarch64
ARCH := $(if $(filter qemu_virt_aarch64,$(MICROKIT_BOARD)),aarch64,x86_64)
export SEL4_HOST := $(ARCH)-linux-musl
TP := $(DEPS)/third_party
TOOLCHAIN ?= clang
SDDF_CUSTOM_LIBC := 1
ifeq ($(ARCH),aarch64)
UART_DRIV_DIR := arm
TIMER_DRIV_DIR := arm
endif
include $(SDDF)/tools/make/board/common.mk

SYSTEM_FILE := gnu-sel4.system
IMAGE_FILE  := loader.img
REPORT_FILE := report.txt

# --- sDDF components: console (COM1), disk and network (virtio), timer ---
SERIAL_COMPONENTS := $(SDDF)/serial/components
BLK_COMPONENTS := $(SDDF)/blk/components
NET_COMPONENTS := $(SDDF)/network/components
CFLAGS += -I$(SDDF)/include -I$(SDDF)/include/microkit -Wno-unused-function \
	  -DBOARD_$(MICROKIT_BOARD) -DSDDF_VIRTIO_PCI_TRANSPORT_SKIP_BUS_CHECK
LIBS := --start-group -lmicrokit -Tmicrokit.ld libsddf_util_debug.a --end-group
include $(SDDF)/util/util.mk
include $(SDDF)/drivers/serial/$(UART_DRIV_DIR)/serial_driver.mk
include $(SERIAL_COMPONENTS)/serial_components.mk
include $(SDDF)/drivers/blk/$(BLK_DRIV_DIR)/blk_driver.mk
include $(BLK_COMPONENTS)/blk_components.mk
include $(SDDF)/drivers/network/$(NET_DRIV_DIR)/eth_driver.mk
include $(NET_COMPONENTS)/network_components.mk
vpath %.c $(SDDF)

PLATFORM ?= qemu
export PLATFORM
ETH_ELF := eth_driver.elf
BLK_ELFS := blk_driver.elf blk_virt.elf
ifeq ($(PLATFORM),qemu-arm)
SERVER_FLAGS := -DNO_ACPI_POWEROFF
else ifneq ($(PLATFORM),qemu)
$(error unknown PLATFORM $(PLATFORM): qemu or qemu-arm)
endif

ifdef TRACE
SERVER_FLAGS += -DTRACE_COMM='"$(TRACE)"' $(if $(TRACE_CONSOLE),-DTRACE_CONSOLE)
endif

PROFILE ?= dev
# Console: serial (UART COM1) or graphical (screen + PS/2 keyboard and mouse: console/fbcon.c).
# PROFILE=desktop is graphical by default (meta.py has the same choice)
CONSOLE ?= $(if $(filter desktop,$(PROFILE)),graphical,serial)
export CONSOLE

ifeq ($(ARCH),aarch64)
include $(POSIX)/system-arm.mk
else
IMAGES := serial_driver.elf serial_virt_tx.elf serial_virt_rx.elf $(BLK_ELFS) \
	  $(ETH_ELF) network_virt_rx.elf network_virt_tx.elf timer_driver.elf \
	  fs_ext2.elf posix_server.elf netstack.elf netstack_copy.elf timer_ticker.elf \
	  $(if $(filter graphical,$(CONSOLE)),fbcon.elf)
$(IMAGES): libsddf_util_debug.a

timer_driver.o: $(POSIX)/timer/hpet_timer.c
	$(CC) $(CFLAGS) $(if $(TIMER_TICKER_ONLY),-DTIMER_TICKER_ONLY) -c $< -o $@
timer_driver.elf: timer_driver.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
timer_ticker.o: $(POSIX)/timer/ticker.c
	$(CC) $(CFLAGS) -c $< -o $@
timer_ticker.elf: timer_ticker.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
endif

# --- syscall tables generated from musl (Linux x86_64 numbers and names) ---
MUSL_SRC := $(TP)/musl-1.2.6
syscall_nr.h: $(MUSL_SRC)/arch/x86_64/bits/syscall.h.in
	cp $< $@
syscall_names.h: $(MUSL_SRC)/arch/x86_64/bits/syscall.h.in
	{ echo 'static const char *const syscall_names[] = {'; \
	  sed -n 's/^#define __NR_\([a-z0-9_]*\)[[:space:]]*\([0-9]*\)$$/  [\2] = "\1",/p' $<; \
	  echo '};'; } > $@

# --- graphical console: screen + PS/2 keyboard as the sDDF "serial driver" (console/) ---
SPLEEN := $(TP)/spleen/spleen-8x16.bdf
font_spleen.h: $(SPLEEN) $(POSIX)/tools/bdf2c.py
	python3 $(POSIX)/tools/bdf2c.py $< $@
console_%.o: $(POSIX)/console/%.c $(POSIX)/console/term.h $(POSIX)/console/keymap.h $(POSIX)/console/layouts.h font_spleen.h
	$(CC) $(CFLAGS) $(FBCON_FLAGS) -I$(POSIX)/include -I. -c $< -o $@
FBCON_OBJS := console_fbcon.o console_term.o console_keymap.o console_layouts.o
fbcon.elf: $(FBCON_OBJS)
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- POSIX server: dispatch + processes + terminal + VFS ---
SERVER_SRCS := microkit_main posix_server log proc tty vfs vfs_pipe vfs_evfd vfs_net vfs_loop vfs_unix clock mem procfs cred perf memcpy futex tmpfs cap text_cache fbdev
SERVER_DEPS := $(wildcard $(POSIX)/server/*.h) $(wildcard $(POSIX)/include/sel4posix/*.h) \
	       syscall_nr.h syscall_names.h
server_%.o: $(POSIX)/server/%.c $(SERVER_DEPS)
	$(CC) $(CFLAGS) $(SERVER_FLAGS) -I$(POSIX)/include -I. -c $< -o $@
posix_server.elf: $(addprefix server_,$(addsuffix .o,$(SERVER_SRCS)))
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- ext2 file server ---
fs_ext2.o: $(POSIX)/fs/ext2/fs_ext2.c $(POSIX)/include/sel4posix/fs_protocol.h
	$(CC) $(CFLAGS) -I$(POSIX)/include -DBUILD_TIME=$(shell date +%s) -c $< -o $@
fs_ext2.elf: fs_ext2.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- sysroot for programs: ported musl + runtime + sel4-cc ---
SYSROOT := $(BUILD_DIR)/sysroot
LIBC    := $(SYSROOT)/lib/libc.a
SEL4CC  := $(SYSROOT)/bin/sel4-cc
SEL4CXX := $(SYSROOT)/bin/sel4-c++
$(LIBC): $(POSIX)/musl/port-musl.sh
	$(POSIX)/musl/port-musl.sh $(MUSL_SRC) /tmp/musl-sel4-$(ARCH) $(SYSROOT) $(ARCH)

rt_sysmap.h: $(POSIX)/tools/gen-sysmap.py $(MUSL_SRC)/arch/x86_64/bits/syscall.h.in $(MUSL_SRC)/arch/aarch64/bits/syscall.h.in
	python3 $< $(MUSL_SRC) > $@
RT_ARCH_FLAGS := $(if $(filter aarch64,$(ARCH)),-mstrict-align,-mfsgsbase)
RT_CFLAGS := --target=$(ARCH)-linux-musl -O2 -g -Wall -fno-pic -fno-stack-protector $(RT_ARCH_FLAGS) \
	     -nostdinc -isystem $(SYSROOT)/include -I$(BOARD_DIR)/include -I$(POSIX)/include -I.
RT_DEPS := $(wildcard $(POSIX)/include/sel4posix/*.h) $(POSIX)/runtime/arch.h rt_sysmap.h $(LIBC)
rt_%.o: $(POSIX)/runtime/%.c $(RT_DEPS)
	clang $(RT_CFLAGS) -c $< -o $@
rt_crt0.o: $(POSIX)/runtime/crt0$(if $(filter aarch64,$(ARCH)),-aarch64).S
	clang --target=$(ARCH)-linux-musl -I$(POSIX)/include -c $< -o $@
$(SYSROOT)/lib/crt0.o: rt_crt0.o
	mkdir -p $(dir $@) && cp $< $@
$(SYSROOT)/lib/libsel4posix.a: rt_start.o rt_syscall.o
	mkdir -p $(dir $@) && rm -f $@ && llvm-ar rcs $@ $^
$(SEL4CC): $(POSIX)/tools/sel4-cc
	mkdir -p $(dir $@) && cp $< $@ && echo $(ARCH) > $(SYSROOT)/arch
$(SEL4CXX): $(POSIX)/tools/sel4-c++
	mkdir -p $(dir $@) && cp $< $@ && chmod +x $@
SYSROOT_READY := $(LIBC) $(SYSROOT)/lib/crt0.o $(SYSROOT)/lib/libsel4posix.a $(SEL4CC) $(SEL4CXX)
sysroot: $(SYSROOT_READY)

LLVM_SRC := $(firstword $(wildcard $(POSIX)/../../third_party/llvm-project-18.1.8 $(TP)/llvm-project-18.1.8))
LIBCXX := libcxx/.built
$(LIBCXX): $(SYSROOT_READY) $(POSIX)/ports/libcxx/build-libcxx.sh
	$(POSIX)/ports/libcxx/build-libcxx.sh $(LLVM_SRC) libcxx $(SYSROOT)

LLVM_BUILT := llvm/.built
$(LLVM_BUILT): $(SYSROOT_READY) $(LIBCXX) $(POSIX)/ports/llvm/build-llvm.sh
	$(POSIX)/ports/llvm/build-llvm.sh $(LLVM_SRC) llvm $(SYSROOT)
llvm/bin/clang llvm/bin/lld: $(LLVM_BUILT) ;

# The native compiler (clang + lld running on GNU/seL4) takes the longest of the whole build:
# NATIVE_LLVM=0 leaves it out (CI does; cc, gcc and ld are then not on the disk)
NATIVE_LLVM ?= 1
LLVM_BINS := $(if $(filter 1,$(NATIVE_LLVM)),llvm/bin/clang:clang llvm/bin/lld:lld)

# --- netstack: FreeBSD TCP/IP stack (F-Stack) ---
FSTACK := $(TP)/f-stack
fstack/fstack.o: $(POSIX)/ports/fstack/build-fstack.sh
	FSTACK=$(FSTACK) $< fstack $(ARCH) > fstack.log 2>&1 || { tail -20 fstack.log; exit 1; }
NET_ARCH_FLAGS := $(if $(filter aarch64,$(ARCH)),-mstrict-align,-mfsgsbase -mrdrnd)
NET_RTLIB := $(if $(filter aarch64,$(ARCH)),$(lastword $(wildcard /usr/lib/gcc-cross/aarch64-linux-gnu/*/libgcc.a)))
NET_CFLAGS := --target=$(ARCH)-none-elf -O2 -g -Wall -fno-pic -fno-stack-protector $(NET_ARCH_FLAGS) \
	      -nostdinc -isystem $(SYSROOT)/include -I$(BOARD_DIR)/include -I$(SDDF)/include \
	      -I$(SDDF)/include/microkit -I$(FSTACK)/lib -I$(POSIX)/include -I$(POSIX)/net/compat -D_GNU_SOURCE -D__thread= -include fstack_host.h -DINET -DINET6
NETSTACK_PREFERRED_IP ?= 10.0.2.16
NET_CFLAGS += $(if $(NETSTACK_PREFERRED_IP),-DNETSTACK_PREFERRED_IP='"$(NETSTACK_PREFERRED_IP)"')
netstack-ip.$(NETSTACK_PREFERRED_IP):
	rm -f netstack-ip.* && touch '$@'
net_%.o: $(POSIX)/net/%.c $(POSIX)/net/netstack.h $(POSIX)/net/dhcp.h $(LIBC) netstack-ip.$(NETSTACK_PREFERRED_IP)
	clang $(NET_CFLAGS) -c $< -o $@
net_tsc.o: $(SDDF)/util/arch_timestamp_counter.c $(LIBC)
	clang $(NET_CFLAGS) -c $< -o $@
netstack.elf: net_netstack.o net_host.o net_dhcp.o net_tsc.o fstack/fstack.o $(LIBC)
	$(LD) $(LDFLAGS) net_netstack.o net_host.o net_dhcp.o net_tsc.o fstack/fstack.o \
		--start-group -lmicrokit -Tmicrokit.ld $(LIBC) $(NET_RTLIB) --end-group -o $@
netstack_copy.elf: network_copy.elf
	cp $< $@
network_copy.elf: libsddf_util_debug.a

# --- programs from apps/<name>/*.c -> bin/<name> ---
SBIN_APPS = init poweroff $(E2FS_PROGS)
SBIN_LINKS := reboot:poweroff halt:poweroff fsck.ext2:e2fsck mkfs.ext2:mke2fs
SETUID_APPS := passwd sudo
# the browser port's desktop: wasmkit/build.sh compiles it, never a native program
WASM_APPS := webdesk
DESKTOP_APPS := compositor wlterm wldemo wltest fbtest greeter files settings
ifeq ($(PROFILE),cloud)
APPS := init poweroff mount netcfg login passwd mol man
else ifeq ($(PROFILE),desktop)
APPS := $(filter-out $(WASM_APPS),$(notdir $(wildcard $(POSIX)/apps/*)))
else
APPS := $(filter-out $(DESKTOP_APPS) $(WASM_APPS),$(notdir $(wildcard $(POSIX)/apps/*)))
endif
BINS := $(addprefix bin/,$(APPS))
.SECONDEXPANSION:
bin/cpptest: $(SYSROOT_READY) $(LIBCXX) $(POSIX)/apps/cpptest/cpptest.cpp
	mkdir -p bin
	$(SEL4CXX) -O2 -std=c++17 -Wall -I$(POSIX)/include -Wl,-s -o $@ $(POSIX)/apps/cpptest/cpptest.cpp
bin/%: $(SYSROOT_READY) $$(wildcard $(POSIX)/apps/%/*.c)
	mkdir -p bin
	$(SEL4CC) -O2 -Wall -I$(POSIX)/include -Wl,-s -o $@ $(wildcard $(POSIX)/apps/$*/*.c)

# --- ported programs (Cloud-Dev profile) ---
DASH_SRC := $(TP)/dash-0.5.13.5
dash/src/dash: $(SYSROOT_READY) $(POSIX)/ports/dash/build-dash.sh $(POSIX)/ports/dash/mksignames.c
	$(POSIX)/ports/dash/build-dash.sh $(DASH_SRC) dash $(SYSROOT)
dash.bin: dash/src/dash
	llvm-strip -o $@ $<

CU_SRC := $(TP)/coreutils-9.12
coreutils/src/coreutils: $(SYSROOT_READY) $(POSIX)/ports/coreutils/build-coreutils.sh
	$(POSIX)/ports/coreutils/build-coreutils.sh $(CU_SRC) coreutils $(SYSROOT)
coreutils.bin: coreutils/src/coreutils
	llvm-strip -o $@ $<

NC_SRC := $(TP)/ncurses-6.6
NCURSES := ncurses/.built
$(NCURSES): $(SYSROOT_READY) $(POSIX)/ports/ncurses/build-ncurses.sh
	$(POSIX)/ports/ncurses/build-ncurses.sh $(NC_SRC) ncurses $(SYSROOT)
	touch $@
NC_PROGS := clear tput reset tset infocmp tic toe tabs
ncurses/inst/usr/bin/%: $(NCURSES)
	@test -f $@

ZSH_SRC := $(TP)/zsh-5.9.2
zsh/Src/zsh: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/zsh/build-zsh.sh
	$(POSIX)/ports/zsh/build-zsh.sh $(ZSH_SRC) zsh $(SYSROOT)

VIM_SRC := $(TP)/vim-9.2.1172
vim/src/vim: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/vim/build-vim.sh
	$(POSIX)/ports/vim/build-vim.sh $(VIM_SRC) vim $(SYSROOT)
vim.bin: vim/src/vim
	llvm-strip -o $@ $<

PROCPS_SRC := $(TP)/procps-ng-4.0.7
PROCPS_PROGS := ps top free uptime pgrep pkill pidof watch vmstat pwdx tload
procps/.built: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/procps/build-procps.sh
	$(POSIX)/ports/procps/build-procps.sh $(PROCPS_SRC) procps $(SYSROOT)
	mkdir -p procps/bin && for p in $(PROCPS_PROGS); do llvm-strip -o procps/bin/$$p procps/inst/usr/local/bin/$$p; done
	touch $@
$(addprefix procps/bin/,$(PROCPS_PROGS)): procps/.built ;

MBEDTLS_SRC := $(TP)/mbedtls-3.6.7
CURL_SRC := $(TP)/curl-8.22.0
CACERT := $(TP)/cacert/cacert.pem
curl/curl/src/curl: $(SYSROOT_READY) $(POSIX)/ports/curl/build-curl.sh
	$(POSIX)/ports/curl/build-curl.sh $(MBEDTLS_SRC) $(CURL_SRC) $(CACERT) curl $(SYSROOT)
curl.bin: curl/curl/src/curl
	llvm-strip -o $@ $<

SOCAT_SRC := $(TP)/socat-1.8.1.3
socat/socat: $(SYSROOT_READY) $(POSIX)/ports/socat/build-socat.sh
	$(POSIX)/ports/socat/build-socat.sh $(SOCAT_SRC) socat $(SYSROOT)
socat.bin: socat/socat
	llvm-strip -o $@ $<
DROPBEAR_SRC := $(TP)/dropbear-2026.94
dropbear/dropbearmulti: $(SYSROOT_READY) $(POSIX)/ports/dropbear/build-dropbear.sh
	$(POSIX)/ports/dropbear/build-dropbear.sh $(DROPBEAR_SRC) dropbear $(SYSROOT)
dropbear.bin: dropbear/dropbearmulti
	llvm-strip -o $@ $<

GNU_PKGS := grep-3.12 sed-4.10 findutils-4.11.0 diffutils-3.12 tar-1.35 gzip-1.15 less-710 screen-5.0.2
GNU_PROGS := grep/grep grep/egrep grep/fgrep sed/sed findutils/find findutils/xargs \
	     diffutils/cmp diffutils/diff diffutils/diff3 diffutils/sdiff tar/tar \
	     gzip/gzip gzip/gunzip gzip/zcat gzip/zgrep gzip/zless gzip/zmore gzip/zdiff gzip/zcmp less/less \
	     screen/screen
GNU_ARGS_diffutils := gl_cv_func_strcasecmp_works=yes
GNU_ARGS_less := --with-regex=posix LIBS=-lncursesw
GNU_ARGS_screen := --disable-pam LIBS=-lncursesw
gnu-%/.built: $(SYSROOT_READY) $(NCURSES) $(POSIX)/ports/gnu/build-gnu.sh
	$(POSIX)/ports/gnu/build-gnu.sh $(TP)/$(filter $*-%,$(GNU_PKGS)) gnu-$* $(SYSROOT) $(GNU_ARGS_$*)
	touch $@
$(foreach n,$(sort $(dir $(GNU_PROGS))),$(eval gnu-$(n)bin/%: gnu-$(n).built ; @test -f $$@))
GNU_BINS := $(foreach p,$(GNU_PROGS),gnu-$(dir $(p))bin/$(notdir $(p)):$(notdir $(p)))

E2FS_SRC := $(TP)/e2fsprogs-1.47.4
E2FS_PROGS := e2fsck mke2fs tune2fs dumpe2fs resize2fs
e2fsprogs/.built: $(SYSROOT_READY) $(POSIX)/ports/e2fsprogs/build-e2fsprogs.sh
	$(POSIX)/ports/e2fsprogs/build-e2fsprogs.sh $(E2FS_SRC) e2fsprogs $(SYSROOT)
	touch $@
$(addprefix e2fsprogs/bin/,$(E2FS_PROGS)): e2fsprogs/.built ;

SUDO_SRC := $(TP)/sudo-1.9.17p2
sudo/.built: $(SYSROOT_READY) $(POSIX)/ports/sudo/build-sudo.sh
	$(POSIX)/ports/sudo/build-sudo.sh $(SUDO_SRC) sudo $(SYSROOT)
	touch $@
sudo/bin/sudo sudo/bin/visudo: sudo/.built ;

ifeq ($(PROFILE),cloud)
EXTRA_BINS := dash.bin:dash coreutils.bin:coreutils dropbear.bin:dropbearmulti e2fsprogs/bin/e2fsck:e2fsck
else
EXTRA_BINS := dash.bin:dash sudo/bin/sudo:sudo sudo/bin/visudo:visudo coreutils.bin:coreutils zsh/Src/zsh:zsh vim.bin:vim curl.bin:curl \
	      socat.bin:socat dropbear.bin:dropbearmulti $(LLVM_BINS) $(GNU_BINS) \
	      $(foreach p,$(NC_PROGS),ncurses/inst/usr/bin/$(p):$(p)) \
	      $(foreach p,$(PROCPS_PROGS),procps/bin/$(p):$(p)) \
	      $(foreach p,$(E2FS_PROGS),e2fsprogs/bin/$(p):$(p))
endif

SKARNET_PKGS := skalibs-2.15.1.0 execline-2.9.9.2 s6-2.15.1.0 s6-rc-0.7.0.0
sk_dir = $(TP)/$(firstword $(filter $(1)-%,$(SKARNET_PKGS)))
sk-skalibs/.built: $(SYSROOT_READY) $(POSIX)/ports/skarnet/build-skarnet.sh
sk-execline/.built: sk-skalibs/.built
sk-s6/.built: sk-execline/.built
sk-s6-rc/.built: sk-s6/.built
sk-%/.built:
	$(POSIX)/ports/skarnet/build-skarnet.sh $(call sk_dir,$*) sk-$* $(SYSROOT)
	touch $@
SKARNET_BUILT := sk-execline/.built sk-s6/.built sk-s6-rc/.built

# --- licenses ---
gnu_dir = $(firstword $(subst -, ,$(1)))
LICENSE_FILES := gnu-sel4:$(POSIX)/../../LICENSE gnu-sel4:$(POSIX)/../../THIRD_PARTY.md \
	sel4:$(MICROKIT_SDK)/LICENSES/GPL-2.0-only.txt sel4:$(MICROKIT_SDK)/LICENSES/BSD-2-Clause.txt \
	microkit:$(MICROKIT_SDK)/LICENSES/BSD-2-Clause.txt sddf:$(SDDF)/LICENSES/BSD-2-Clause.txt \
	musl:$(TP)/musl-1.2.6/COPYRIGHT f-stack:$(TP)/f-stack/LICENSE \
	dash:$(TP)/dash-0.5.13.5/COPYING zsh:$(TP)/zsh-5.9.2/LICENCE vim:$(TP)/vim-9.2.1172/LICENSE \
	ncurses:$(TP)/ncurses-6.6/COPYING coreutils:$(TP)/coreutils-9.12/COPYING \
	$(foreach p,$(GNU_PKGS),$(call gnu_dir,$(p)):$(TP)/$(p)/COPYING) \
	less:$(TP)/less-710/LICENSE e2fsprogs:$(E2FS_SRC)/NOTICE e2fsprogs:$(E2FS_SRC)/lib/uuid/COPYING \
	procps-ng:$(TP)/procps-ng-4.0.7/COPYING procps-ng:$(TP)/procps-ng-4.0.7/COPYING.LIB \
	curl:$(TP)/curl-8.22.0/COPYING mbedtls:$(TP)/mbedtls-3.6.7/LICENSE \
	socat:$(TP)/socat-1.8.1.3/COPYING socat:$(TP)/socat-1.8.1.3/COPYING.OpenSSL \
	dropbear:$(TP)/dropbear-2026.94/LICENSE sudo:$(TP)/sudo-1.9.17p2/LICENSE.md \
	$(foreach p,$(SKARNET_PKGS),$(call gnu_dir,$(p)):$(TP)/$(p)/COPYING) \
	llvm-compiler-rt:$(SDDF)/LICENSES/Apache-2.0.txt llvm-compiler-rt:$(SDDF)/LICENSES/LLVM-exception.txt
licenses/.built: $(foreach l,$(LICENSE_FILES),$(lastword $(subst :, ,$(l))))
	rm -rf licenses && mkdir licenses
	for l in $(LICENSE_FILES); do d=licenses/$${l%%:*}; mkdir -p $$d; cp $${l#*:} $$d/; done
	mkdir -p licenses/freebsd licenses/ca-certificates
	sed -n '1,/\*\//p' $(TP)/f-stack/freebsd/sys/queue.h > licenses/freebsd/BSD-3-Clause
	echo "Mozilla CA certificates (from https://curl.se/ca/cacert.pem): MPL-2.0, https://mozilla.org/MPL/2.0/" \
		> licenses/ca-certificates/LICENSE
	touch $@

ifeq ($(PROFILE),cloud)
DATA_TREES := $(POSIX)/rootfs/etc/s6-rc:/etc/s6-rc $(POSIX)/rootfs/usr/share/man:/usr/share/man
LINKS := sh:dash zsh:dash docker:mol podman:mol ssh:dropbearmulti dbclient:dropbearmulti scp:dropbearmulti dropbearkey:dropbearmulti dropbear:dropbearmulti
TERMINFO :=
else
DATA_TREES := $(POSIX)/rootfs/etc/s6-rc:/etc/s6-rc $(POSIX)/rootfs/usr/share/man:/usr/share/man \
	      $(if $(filter desktop,$(PROFILE)),$(POSIX)/rootfs/usr/share/wayland:/usr/share/wayland) \
	      zsh/inst/usr/share/zsh:/usr/share/zsh vim/runtime-min:/usr/share/vim/vim92 curl/ssl:/etc/ssl/certs \
	      $(SYSROOT)/include:/usr/include $(SYSROOT)/lib:/usr/lib \
	      licenses:/usr/share/licenses
LINKS := sh:dash vi:vim chpasswd:passwd docker:mol podman:mol \
	 clang++:clang cc:sel4-cc gcc:sel4-cc c++:sel4-c++ g++:sel4-c++ ld.lld:lld ld:lld \
	 ssh:dropbearmulti dbclient:dropbearmulti scp:dropbearmulti dropbearkey:dropbearmulti dropbear:dropbearmulti
TERMINFO := x/xterm x/xterm-256color x/xterm-color v/vt100 v/vt102 v/vt220 l/linux s/screen s/screen-256color d/dumb a/ansi
endif

# --- desktop: libwayland, the compositor and its clients (PROFILE=desktop) ---
WAYLAND_TP := $(if $(wildcard /work/third_party/libffi-3.4.6),/work/third_party,$(TP))
$(SYSROOT)/lib/libffi.a: $(SYSROOT_READY) $(POSIX)/ports/wayland/build-libffi.sh
	$(POSIX)/ports/wayland/build-libffi.sh $(WAYLAND_TP)/libffi-3.4.6 libffi $(SYSROOT)
$(SYSROOT)/lib/libwayland-server.a: $(SYSROOT)/lib/libffi.a $(POSIX)/ports/wayland/build-wayland.sh
	$(POSIX)/ports/wayland/build-wayland.sh $(WAYLAND_TP)/wayland-1.23.0 wayland $(SYSROOT)
bin/wltest: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a $(POSIX)/apps/wltest/wltest.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wltest/wltest.c -lxdg-shell -lwayland-server -lwayland-client -lffi
# the desktop's shared code: drawing, theme, keyboard layouts; ui.c for the Wayland programs
KEYMAP_SRCS := $(POSIX)/console/keymap.c $(POSIX)/console/layouts.c
DESK_SRCS := $(POSIX)/desktop/gfx.c $(POSIX)/desktop/theme.c $(KEYMAP_SRCS)
DESK_DEPS := $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a font_spleen.h $(DESK_SRCS) \
	     $(wildcard $(POSIX)/desktop/*.h) $(POSIX)/console/keymap.h $(POSIX)/console/layouts.h
DESK_CFLAGS := -O2 -Wall -I. -I$(POSIX)/desktop -I$(POSIX)/console -I$(SYSROOT)/include
bin/compositor: $(DESK_DEPS) $(wildcard $(POSIX)/apps/compositor/*.[ch])
	mkdir -p bin
	$(SEL4CC) $(DESK_CFLAGS) -g -o $@ $(wildcard $(POSIX)/apps/compositor/*.c) $(DESK_SRCS) -lxdg-shell -lwayland-server -lffi
bin/files bin/settings: bin/%: $(DESK_DEPS) $(POSIX)/desktop/ui.c $$(wildcard $(POSIX)/apps/%/*.c)
	mkdir -p bin
	$(SEL4CC) $(DESK_CFLAGS) -Wl,-s -o $@ $(wildcard $(POSIX)/apps/$*/*.c) $(POSIX)/desktop/ui.c $(DESK_SRCS) -lxdg-shell -lwayland-client -lffi
bin/greeter: $(DESK_DEPS) $(POSIX)/apps/greeter/greeter.c
	mkdir -p bin
	$(SEL4CC) $(DESK_CFLAGS) -Wl,-s -o $@ $(POSIX)/apps/greeter/greeter.c $(DESK_SRCS)
bin/wldemo: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a $(POSIX)/apps/wldemo/wldemo.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wldemo/wldemo.c -lxdg-shell -lwayland-client -lffi
bin/wlterm: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a font_spleen.h $(POSIX)/apps/wlterm/wlterm.c $(POSIX)/console/term.c $(KEYMAP_SRCS) $(POSIX)/console/layouts.h
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I. -I$(POSIX)/console -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wlterm/wlterm.c $(POSIX)/console/term.c $(KEYMAP_SRCS) -lxdg-shell -lwayland-client -lffi
# --- system description + sDDF configuration patched into each ELF ---
ifneq ($(ARCH),aarch64)
# Switching consoles (make CONSOLE=serial|graphical) regenerates the system description
console.$(CONSOLE):
	rm -f console.* && touch $@
$(SYSTEM_FILE): $(POSIX)/meta.py $(IMAGES) console.$(CONSOLE)
	PYTHONPATH=$(SDDF)/tools/meta:$$PYTHONPATH python3 $(POSIX)/meta.py --sddf $(SDDF) \
		--board $(MICROKIT_BOARD) --output . --sdf $@
	sed -i -E 's|(<memory_region name="netstack_heap" size="0x[0-9a-f]+") />|\1 page_size="0x200000" />|' $@
	if [ "$(CONSOLE)" = serial ]; then \
	  $(OBJCOPY) --update-section .device_resources=serial_driver_device_resources.data serial_driver.elf && \
	  $(OBJCOPY) --update-section .serial_driver_config=serial_driver_config.data serial_driver.elf; \
	else \
	  $(OBJCOPY) --update-section .serial_driver_config=serial_driver_config.data fbcon.elf; \
	fi
	$(OBJCOPY) --update-section .serial_virt_rx_config=serial_virt_rx.data serial_virt_rx.elf
	$(OBJCOPY) --update-section .serial_virt_tx_config=serial_virt_tx.data serial_virt_tx.elf
	$(OBJCOPY) --update-section .serial_client_config=serial_client_posix_server.data posix_server.elf
	$(OBJCOPY) --update-section .timer_client_config=timer_client_posix_server.data posix_server.elf
	$(OBJCOPY) --update-section .device_resources=blk_driver_device_resources.data blk_driver.elf
	$(OBJCOPY) --update-section .blk_driver_config=blk_driver.data blk_driver.elf
	$(OBJCOPY) --update-section .blk_virt_config=blk_virt.data blk_virt.elf
	$(OBJCOPY) --update-section .blk_client_config=blk_client_fs_ext2.data fs_ext2.elf
	$(OBJCOPY) --update-section .device_resources=eth_driver_device_resources.data $(ETH_ELF)
	$(OBJCOPY) --update-section .net_driver_config=net_driver.data $(ETH_ELF)
	$(OBJCOPY) --update-section .net_virt_rx_config=net_virt_rx.data network_virt_rx.elf
	$(OBJCOPY) --update-section .net_virt_tx_config=net_virt_tx.data network_virt_tx.elf
	$(OBJCOPY) --update-section .device_resources=timer_driver_device_resources.data timer_driver.elf
	$(OBJCOPY) --update-section .net_client_config=net_client_netstack.data netstack.elf
	$(OBJCOPY) --update-section .timer_client_config=timer_client_netstack.data netstack.elf
	$(OBJCOPY) --update-section .net_copy_config=net_copy_netstack_net_copier.data netstack_copy.elf
endif

$(IMAGE_FILE) $(REPORT_FILE): $(IMAGES) $(SYSTEM_FILE)
	$(MICROKIT_TOOL) $(SYSTEM_FILE) --search-path . --board $(MICROKIT_BOARD) \
		--config $(MICROKIT_CONFIG) -o $(IMAGE_FILE) -r $(REPORT_FILE)
	[ "$(ARCH)" != x86_64 ] || cp $(BOARD_DIR)/elf/sel4_32.elf .

# --- disk: MBR with single ext2 partition (GNU/seL4) ---
ifeq ($(PROFILE),cloud)
DISK := $(BUILD_DIR)/cloud-fs.img
EXT2_MB ?= 8
CLOUD_SKARNET_BINS := s6-svscan s6-supervise s6-svc s6-svok s6-svstat s6-svlisten s6-svlisten1 s6-ftrigrd \
		      s6-sudo s6-sudod s6-sudoc s6-envuidgid s6-fdholder-daemon s6-fdholder-retrieve \
		      s6-fdholderd s6-ipcserver-access s6-ipcserver-socketbinder s6-ipcserverd s6-ipcclient \
		      s6-rc s6-rc-init s6-rc-compile s6-rc-oneshot-run s6-rc-fdholder-filler execline
INSTALL_EXTRA_DEPS :=
else ifeq ($(PLATFORM),qemu-arm)
DISK := $(dir $(realpath $(POSIX)/disk.img))disk-arm.img
EXT2_MB ?= 256
INSTALL_EXTRA_DEPS := licenses/.built zsh/Src/zsh vim/src/vim procps/.built
else
DISK := $(POSIX)/disk.img
EXT2_MB ?= 256
INSTALL_EXTRA_DEPS := licenses/.built zsh/Src/zsh vim/src/vim procps/.built
endif
$(DISK):
	set -e; \
	d=$$(readlink -f $@); \
	truncate -s $(EXT2_MB)M part.img; \
	mke2fs -q -F -t ext2 -b 4096 -I 256 $(if $(filter cloud,$(PROFILE)),-m 0 -N 512) -L gnu-sel4 -O ^dir_index,^resize_inode \
		-E root_owner=0:0 -d $(POSIX)/rootfs part.img; \
	truncate -s $$(( 1 + $(EXT2_MB) ))M $$d.tmp; \
	printf 'label: dos\nstart=2048, size=%sMiB, type=83\n' $(EXT2_MB) | sfdisk -q $$d.tmp; \
	dd if=part.img of=$$d.tmp bs=1M seek=1 conv=notrunc status=none; \
	rm part.img; mv $$d.tmp $$d; \
	echo "disk created: $$d (ext2 $(EXT2_MB) MiB)"

ifeq ($(PROFILE),cloud)
SYSFILES := etc/motd etc/profile etc/rc etc/shells etc/resolv.conf
else
SYSFILES := etc/motd etc/profile etc/rc etc/zshrc etc/zprofile etc/zlogin etc/shells \
	    etc/resolv.conf usr/share/vim/vimrc etc/tests.sh bin/nc bin/testall bin/sel4-cc bin/sel4-c++
endif
INITFILES := etc/passwd:0644 etc/group:0644 etc/shadow:0600 etc/sudoers:0440 etc/netcfg.conf:0644 etc/hosts:0644
HOMES := user:1000 $(if $(filter desktop,$(PROFILE)),x:1002)
# PROFILE=desktop adds its test account (desktop/accounts) to new and existing disks alike
ACCOUNTS := $(if $(filter desktop,$(PROFILE)),$(POSIX)/desktop/accounts)
EXTRA_BINS ?=
LINKS ?=
install.stamp: $(DISK) $(SKARNET_BUILT) $(BINS) $(foreach b,$(EXTRA_BINS),$(firstword $(subst :, ,$(b)))) $(INSTALL_EXTRA_DEPS) \
	       $(addprefix $(POSIX)/rootfs/,$(SYSFILES)) $(addprefix $(POSIX)/rootfs/,$(foreach i,$(INITFILES),$(firstword $(subst :, ,$(i))))) $(shell find $(POSIX)/rootfs/etc/s6-rc -type f) \
	       $(if $(ACCOUNTS),$(wildcard $(ACCOUNTS)/*) $(POSIX)/tools/merge_accounts.py)
	set -e; \
	python3 -c 'import fcntl,sys; fcntl.lockf(open(sys.argv[1],"r+b"), fcntl.LOCK_EX | fcntl.LOCK_NB)' $(DISK) 2>/dev/null \
		|| { echo "ERROR: $(DISK) is in use (QEMU running?): close it and run make again"; exit 1; }; \
	part1=$$(python3 -c 'import sys; m=open(sys.argv[1],"rb").read(512); print(int.from_bytes(m[458:462],"little")//2048)' $(DISK)); \
	[ $$part1 -ge $(EXT2_MB) ] || echo "NOTE: the ext2 partition of $(DISK) has $$part1 MiB (new disks: $(EXT2_MB)): make disk-grow"; \
	dd if=$(DISK) of=part.img bs=1M skip=1 count=$$part1 conv=sparse status=none; \
	rm -f accounts.*; \
	if [ -n "$(ACCOUNTS)" ]; then for f in passwd group shadow; do \
	  if debugfs -R "stat /etc/$$f" part.img 2>&1 | grep -q "not found"; then cp $(POSIX)/rootfs/etc/$$f accounts.$$f.base; \
	  else debugfs -R "dump /etc/$$f accounts.$$f.base" part.img >/dev/null 2>&1; fi; \
	  python3 $(POSIX)/tools/merge_accounts.py $$f accounts.$$f.base $(ACCOUNTS)/$$f accounts.$$f; done; fi; \
	{ echo "mkdir /sbin"; echo "mkdir /mnt"; echo "mkdir /run"; echo "mkdir /ram"; \
	  for b in $(BINS) $(EXTRA_BINS); do \
	    src=$${b%%:*}; name=$$(basename $${b##*:}); dir=/bin; \
	    case " $(SBIN_APPS) " in *" $$name "*) dir=/sbin;; esac; \
	    mode=0100755; case " $(SETUID_APPS) " in *" $$name "*) mode=0104755;; esac; \
	    echo "rm $$dir/$$name"; echo "write $$src $$dir/$$name"; echo "sif $$dir/$$name mode $$mode"; \
	    echo "sif $$dir/$$name uid 0"; echo "sif $$dir/$$name gid 0"; \
	  done; \
	  for l in $(LINKS); do echo "rm /bin/$${l%%:*}"; echo "symlink /bin/$${l%%:*} $${l##*:}"; done; \
	  for l in $(SBIN_LINKS); do echo "rm /sbin/$${l%%:*}"; echo "symlink /sbin/$${l%%:*} $${l##*:}"; done; \
	  if [ "$(PROFILE)" != cloud ]; then \
	    for p in $$(cat coreutils/programs.txt); do echo "rm /bin/$$p"; echo "symlink /bin/$$p coreutils"; done; \
	  else \
	    for p in cat cp echo ln mkdir mv rm sleep env test true false ls chmod id uname hostname; do echo "rm /bin/$$p"; echo "symlink /bin/$$p coreutils"; done; \
	  fi; \
	  for f in $(patsubst %/.built,%/bin/*,$(SKARNET_BUILT)); do name=$$(basename $$f); \
	    if [ "$(PROFILE)" = cloud ]; then case " $(CLOUD_SKARNET_BINS) " in *" $$name "*) ;; *) continue;; esac; fi; \
	    echo "rm /bin/$$name"; echo "write $$f /bin/$$name"; echo "sif /bin/$$name mode 0100755"; \
	    echo "sif /bin/$$name uid 0"; echo "sif /bin/$$name gid 0"; done; \
	  echo "mkdir /usr/libexec"; for f in $(patsubst %/.built,%/libexec/*,$(SKARNET_BUILT)); do \
	    [ -f $$f ] || continue; name=$$(basename $$f); echo "rm /usr/libexec/$$name"; \
	    echo "write $$f /usr/libexec/$$name"; echo "sif /usr/libexec/$$name mode 0100755"; done; \
	  cat $(patsubst %/.built,%/links.txt,$(SKARNET_BUILT)) | while read name target; do \
	    echo "rm /bin/$$name"; echo "symlink /bin/$$name $$target"; done; \
	  for d in /usr /usr/share /usr/share/terminfo; do echo "mkdir $$d"; done; \
	  if [ -n "$(TERMINFO)" ]; then for t in $(TERMINFO); do echo "mkdir /usr/share/terminfo/$${t%%/*}"; \
	    echo "rm /usr/share/terminfo/$$t"; echo "write ncurses/inst/usr/share/terminfo/$$t /usr/share/terminfo/$$t"; done; fi; \
	  for tr in $(DATA_TREES); do src=$${tr%%:*}; dst=$${tr##*:}; echo "mkdir $$(dirname $$dst)"; \
	    (cd $$src && find . -type d | sed "s|^\.|$$dst|; s|^|mkdir |"; \
	     find . -type f | while read f; do f=$${f#./}; echo "rm $$dst/$$f"; echo "write $$src/$$f $$dst/$$f"; done); done; \
	  for f in $(SYSFILES); do echo "rm /$$f"; echo "write $(POSIX)/rootfs/$$f /$$f"; \
	    echo "sif /$$f uid 0"; echo "sif /$$f gid 0"; done; \
	  if [ "$(PROFILE)" != cloud ]; then \
	    echo "sif /bin/testall mode 0100755"; \
	    echo "sif /bin/sel4-cc mode 0100755"; \
	    echo "sif /bin/sel4-c++ mode 0100755"; \
	  fi; \
	  echo "rm /etc/mtab"; echo "symlink /etc/mtab /proc/mounts"; \
	  if [ "$(RO_ROOT)" = 1 ]; then \
	    echo "rm /etc/ro-root"; echo "write /dev/null /etc/ro-root"; echo "sif /etc/ro-root mode 0100644"; \
	  fi; \
	  for i in $(INITFILES); do f=$${i%%:*}; \
	    if [ -f accounts.$${f##*/} ]; then echo "rm /$$f"; echo "write accounts.$${f##*/} /$$f"; \
	    elif debugfs -R "stat /$$f" part.img 2>&1 | grep -q "not found"; then \
	      echo "write $(POSIX)/rootfs/$$f /$$f"; fi; \
	    echo "sif /$$f mode 0100$${i##*:}"; echo "sif /$$f uid 0"; echo "sif /$$f gid 0"; done; \
	} > install.cmds.0; \
	awk '{ print } $$1 == "write" { print "sif " $$3 " uid 0"; print "sif " $$3 " gid 0" } \
	     $$1 == "mkdir" { print "sif " $$2 " uid 0"; print "sif " $$2 " gid 0" }' install.cmds.0 > install.cmds; \
	for h in $(HOMES); do echo "mkdir /home/$${h%%:*}"; done >> install.cmds; \
	(cd $(POSIX)/rootfs && find . -mindepth 1 -type d | sed 's|^\.||') | while read d; do \
	  echo "mkdir $$d"; echo "sif $$d uid 0"; echo "sif $$d gid 0"; echo "sif $$d mode 040755"; done >> install.cmds; \
	printf '%s\n' "sif /tmp mode 041777" "sif /dev/shm mode 041777" "sif /root mode 040700" $(foreach h,$(HOMES),"sif /home/$(word 1,$(subst :, ,$(h))) uid $(word 2,$(subst :, ,$(h)))" "sif /home/$(word 1,$(subst :, ,$(h))) gid $(word 2,$(subst :, ,$(h)))" "sif /home/$(word 1,$(subst :, ,$(h))) mode 040700") >> install.cmds; \
	debugfs -w -f install.cmds part.img >/dev/null 2>install.log || { cat install.log; exit 1; }; \
	dd if=part.img of=$(DISK) bs=1M seek=1 conv=notrunc status=none; \
	rm -f part.img accounts.*; touch $@; \
	echo "installed in /bin: $(APPS) $(foreach b,$(EXTRA_BINS),$(lastword $(subst :, ,$(b)))) + $$(wc -l < coreutils/programs.txt) coreutils programs"

cloud.img: $(IMAGE_FILE) install.stamp $(POSIX)/tools/mkcloudimg.sh
	sh $(POSIX)/tools/mkcloudimg.sh $(DISK) $(IMAGE_FILE) sel4_32.elf cloud.img gcp-image.tar.gz

gcp-image.tar.gz: cloud.img
	@true

ifeq ($(PROFILE),cloud)
all: $(IMAGE_FILE) install.stamp cloud.img gcp-image.tar.gz
else
all: $(IMAGE_FILE) install.stamp
endif
.PHONY: all sysroot FORCE
FORCE:
