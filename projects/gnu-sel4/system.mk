#
# GNU/seL4 build rules (copied to build/Makefile and run there, in Docker).
# Input variables: MICROKIT_SDK MICROKIT_BOARD MICROKIT_CONFIG SDDF LIBVMM POSIX BUILD_DIR DEPS
#
# SPDX-License-Identifier: BSD-2-Clause
SUPPORTED_BOARDS := x86_64_generic_vtx x86_64_generic qemu_virt_aarch64
# The processor architecture of the native system (TODO item 16: ARM64 alongside x86_64)
ARCH := $(if $(filter qemu_virt_aarch64,$(MICROKIT_BOARD)),aarch64,x86_64)
# The ports' configure --host (ports/*/build-*.sh)
export SEL4_HOST := $(ARCH)-linux-musl
# Third-party sources (fetch-deps.sh puts them in $(DEPS)/third_party)
TP := $(DEPS)/third_party
TOOLCHAIN ?= clang
SDDF_CUSTOM_LIBC := 1
# sDDF's board snippets name their drivers' directory after a PLATFORM of their own (qemu_virt_aarch64:
# arm), which ours (qemu-arm) would override
ifeq ($(ARCH),aarch64)
UART_DRIV_DIR := arm
TIMER_DRIV_DIR := arm
endif
include $(SDDF)/tools/make/board/common.mk

SYSTEM_FILE := gnu-sel4.system
IMAGE_FILE  := loader.img
REPORT_FILE := report.txt

# --- sDDF components: console (COM1), disk and network (virtio), timer, with their virtualisers ---
# The virtio drivers do not read PCI configuration space: the q35 BARs are fixed (see meta.py)
SERIAL_COMPONENTS := $(SDDF)/serial/components
BLK_COMPONENTS := $(SDDF)/blk/components
NET_COMPONENTS := $(SDDF)/network/components
CFLAGS += -I$(SDDF)/include -I$(SDDF)/include/microkit -I$(LIBVMM)/include -Wno-unused-function \
	  -DBOARD_$(MICROKIT_BOARD) -DSDDF_VIRTIO_PCI_TRANSPORT_SKIP_BUS_CHECK
LIBS := --start-group -lmicrokit -Tmicrokit.ld libsddf_util_debug.a --end-group
include $(SDDF)/util/util.mk
include $(SDDF)/drivers/serial/$(UART_DRIV_DIR)/serial_driver.mk
include $(SERIAL_COMPONENTS)/serial_components.mk
include $(SDDF)/drivers/blk/$(BLK_DRIV_DIR)/blk_driver.mk
include $(BLK_COMPONENTS)/blk_components.mk
include $(SDDF)/drivers/network/$(NET_DRIV_DIR)/eth_driver.mk
include $(NET_COMPONENTS)/network_components.mk
# timer: our copy of sDDF's TSC + HPET driver (timer/hpet_timer.c: deadlines already passed)
include $(LIBVMM)/vmm.mk
vpath %.c $(SDDF) $(LIBVMM)

# --- platform: where the system runs (meta.py has the same choice) ---
#   qemu          (default) QEMU q35 with virtio disk and network and bochs-display
#   latitude7390  a live system for the real Dell Latitude 7390 2-in-1: everything in RAM (the
#                 file system is an image inside fs_ext2, no disk driver at all), the firmware's
#                 1920x1080 framebuffer, no network card driver (net/null_driver.c), no ACPI
#                 power off yet. make iso builds the ISO
#   qemu-arm      QEMU's ARM virt machine (TODO item 16): the serial console, its own disk
#                 (disk-arm.img next to disk.img, virtio-blk over MMIO), the network (virtio-net
#                 over MMIO, netstack); no VM yet
PLATFORM ?= qemu
export PLATFORM
ifeq ($(PLATFORM),qemu)
ETH_ELF := eth_driver.elf
BLK_ELFS := blk_driver.elf blk_virt.elf
else ifeq ($(PLATFORM),latitude7390)
ETH_ELF := net_null.elf
BLK_ELFS :=
LIVE := 1
FBCON_FLAGS := -DFB_LINEAR -DFB_W=1920 -DFB_H=1080 -DFB_STRIDE=1920
SERVER_FLAGS := -DNO_ACPI_POWEROFF
VMM_FLAGS := -DNO_VM_DISK
FS_FLAGS := -DFS_RAMDISK
else ifeq ($(PLATFORM),qemu-arm)
ETH_ELF := eth_driver.elf
BLK_ELFS := blk_driver.elf blk_virt.elf
SERVER_FLAGS := -DNO_ACPI_POWEROFF
else
$(error unknown PLATFORM $(PLATFORM): qemu, latitude7390 or qemu-arm)
endif
# --- the Linux VM (meta.py has the same choice) ---
#   LINUX_VM=yes  (default) the VM with Docker, on a kernel with VT-x
#   LINUX_VM=no   none: a kernel without VT-x (x86_64_generic), no VMM; /dev/linux does not exist.
#                 For machines without VT-x for seL4, such as CI runners (make test LINUX_VM=no)
LINUX_VM ?= yes
export LINUX_VM
# make TRACE=name: posix_server prints every call of the processes called name on the console
# (debugging; touch server/posix_server.c when switching it on or off)
ifdef TRACE
SERVER_FLAGS += -DTRACE_COMM='"$(TRACE)"' $(if $(TRACE_CONSOLE),-DTRACE_CONSOLE)
endif
ifeq ($(LINUX_VM),yes)
VM_ELFS := client_vmm.elf network_copy.elf
else ifeq ($(LINUX_VM),no)
VM_ELFS :=
SERVER_FLAGS += -DNO_LINUX_VM
else
$(error LINUX_VM must be yes or no)
endif

ifeq ($(ARCH),aarch64)
include $(POSIX)/system-arm.mk
else
IMAGES := serial_driver.elf serial_virt_tx.elf serial_virt_rx.elf $(BLK_ELFS) \
	  $(ETH_ELF) network_virt_rx.elf network_virt_tx.elf $(VM_ELFS) timer_driver.elf \
	  fs_ext2.elf posix_server.elf netstack.elf netstack_copy.elf fbcon.elf timer_ticker.elf
$(IMAGES): libsddf_util_debug.a

# make TIMER_TICKER_ONLY=1: never arm the HPET alarm (to check the ticker alone, as on the laptop)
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
console_%.o: $(POSIX)/console/%.c $(POSIX)/console/term.h $(POSIX)/console/keymap.h font_spleen.h
	$(CC) $(CFLAGS) $(FBCON_FLAGS) -I$(POSIX)/include -I. -c $< -o $@
FBCON_OBJS := console_fbcon.o console_term.o console_keymap.o $(if $(filter aarch64,$(ARCH)),console_vinput.o)
fbcon.elf: $(FBCON_OBJS)
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- POSIX server: dispatch + processes + terminal + VFS ---
SERVER_SRCS := microkit_main posix_server log proc tty vfs vfs_pipe vfs_evfd vfs_net vfs_unix clock bridge mem procfs cred perf memcpy fbdev
SERVER_DEPS := $(wildcard $(POSIX)/server/*.h) $(wildcard $(POSIX)/include/sel4posix/*.h) \
	       syscall_nr.h syscall_names.h
server_%.o: $(POSIX)/server/%.c $(SERVER_DEPS)
	$(CC) $(CFLAGS) $(SERVER_FLAGS) -I$(POSIX)/include -I. -c $< -o $@
posix_server.elf: $(addprefix server_,$(addsuffix .o,$(SERVER_SRCS)))
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- ext2 file server ---
fs_ext2.o: $(POSIX)/fs/ext2/fs_ext2.c $(POSIX)/include/sel4posix/fs_protocol.h
	$(CC) $(CFLAGS) $(FS_FLAGS) -I$(POSIX)/include -DBUILD_TIME=$(shell date +%s) -c $< -o $@
ifdef LIVE
# The live file system: the installed partition (see install.stamp), linked into fs_ext2; on
# qemu-arm the same (it sets LIVE)
fs_ext2_ramdisk.o: $(POSIX)/fs/ext2/ramdisk.S live-part1.img
	$(CC) -c -x assembler-with-cpp -DRAMDISK_IMAGE=\"live-part1.img\" -target $(TARGET) $< -o $@
fs_ext2.elf: fs_ext2.o fs_ext2_ramdisk.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
else
fs_ext2.elf: fs_ext2.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
endif

# --- network driver without a network card (live systems on hardware with no driver yet) ---
net_null.o: $(POSIX)/net/null_driver.c
	$(CC) $(CFLAGS) -c $< -o $@
net_null.elf: net_null.o
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

# --- virtual machine VMM (libvmm): minimal Linux VM with Docker ---
VM := $(POSIX)/vm
ifeq ($(ARCH),aarch64)
VM_KERNEL := $(VM)/rootfs/out-arm64/vmlinuz
VM_INITRD := $(VM)/rootfs/out-arm64/initramfs.cpio.gz
VMM_FLAGS :=
$(VM_KERNEL) $(VM_INITRD):
	@echo "Missing ARM64 VM rootfs: run projects/gnu-sel4/vm/rootfs/build-rootfs-arm64.sh"; exit 1
client_arm64.dtb: $(VM)/client_arm64.dts
	dtc -I dts -O dtb -o $@ $< 2>/dev/null
vm_images.o: $(LIBVMM)/tools/package_guest_images.S $(VM_KERNEL) $(VM_INITRD) client_arm64.dtb
	$(CC) -c -g3 -x assembler-with-cpp -DGUEST_KERNEL_IMAGE_PATH=\"$(VM_KERNEL)\" \
		-DGUEST_DTB_IMAGE_PATH=\"client_arm64.dtb\" -DGUEST_INITRD_IMAGE_PATH=\"$(VM_INITRD)\" \
		-target $(TARGET) $< -o $@
client_vmm.elf: vm_client_vmm.o vm_guest_arm64_init.o vm_virtio_vsock.o vm_images.o libvmm.a
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
else
VM_KERNEL := $(VM)/rootfs/out/vmlinuz
VM_INITRD := $(VM)/rootfs/out/initramfs.cpio.gz
$(VM_KERNEL) $(VM_INITRD):
	@echo "Missing the VM rootfs: run 'make vm-rootfs' on the host"; exit 1
vm_dsdt.aml: $(VM)/virtio_pci_dsdt.dsl
	iasl -p $@ $< >/dev/null
vm_images.o: $(LIBVMM)/tools/package_guest_images.S $(VM_KERNEL) $(VM_INITRD) vm_dsdt.aml
	$(CC) -c -g3 -x assembler-with-cpp -DGUEST_KERNEL_IMAGE_PATH=\"$(VM_KERNEL)\" \
		-DGUEST_DSDT_AML_PATH=\"vm_dsdt.aml\" -DGUEST_INITRD_IMAGE_PATH=\"$(VM_INITRD)\" \
		-target $(TARGET) $< -o $@
client_vmm.elf: vm_client_vmm.o vm_guest_arch_init.o vm_virtio_vsock.o vm_images.o libvmm.a
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@
endif
vm_%.o: $(VM)/%.c $(wildcard $(VM)/*.h)
	$(CC) $(CFLAGS) $(VMM_FLAGS) -I$(VM) -c $< -o $@

# --- sysroot for programs: ported musl + runtime + sel4-cc ---
SYSROOT := $(BUILD_DIR)/sysroot
LIBC    := $(SYSROOT)/lib/libc.a
SEL4CC  := $(SYSROOT)/bin/sel4-cc
$(LIBC): $(POSIX)/musl/port-musl.sh
	$(POSIX)/musl/port-musl.sh $(MUSL_SRC) /tmp/musl-sel4-$(ARCH) $(SYSROOT) $(ARCH)

# The runtime speaks x86_64's system call numbers to posix_server on every architecture
# (rt_sysmap.h: the protocol's numbers, and aarch64's mapped to them)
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
	cp $< $@
$(SYSROOT)/lib/libsel4posix.a: rt_start.o rt_syscall.o
	rm -f $@ && llvm-ar rcs $@ $^
$(SEL4CC): $(POSIX)/tools/sel4-cc
	mkdir -p $(dir $@) && cp $< $@ && echo $(ARCH) > $(SYSROOT)/arch
SYSROOT_READY := $(LIBC) $(SYSROOT)/lib/crt0.o $(SYSROOT)/lib/libsel4posix.a $(SEL4CC)
sysroot: $(SYSROOT_READY)

# --- netstack: the FreeBSD TCP/IP stack (F-Stack) as a component, with musl as its libc ---
FSTACK := $(TP)/f-stack
fstack/fstack.o: $(POSIX)/ports/fstack/build-fstack.sh
	FSTACK=$(FSTACK) $< fstack $(ARCH) > fstack.log 2>&1 || { tail -20 fstack.log; exit 1; }
NET_ARCH_FLAGS := $(if $(filter aarch64,$(ARCH)),-mstrict-align,-mfsgsbase -mrdrnd)
# aarch64: musl's printf uses 128-bit long double, whose routines the cross libgcc has (as tools/sel4-cc)
NET_RTLIB := $(if $(filter aarch64,$(ARCH)),$(lastword $(wildcard /usr/lib/gcc-cross/aarch64-linux-gnu/*/libgcc.a)))
NET_CFLAGS := --target=$(ARCH)-none-elf -O2 -g -Wall -fno-pic -fno-stack-protector $(NET_ARCH_FLAGS) \
	      -nostdinc -isystem $(SYSROOT)/include -I$(BOARD_DIR)/include -I$(SDDF)/include \
	      -I$(SDDF)/include/microkit -I$(FSTACK)/lib -I$(POSIX)/include -I$(POSIX)/net/compat -D_GNU_SOURCE -D__thread= -include fstack_host.h -DINET -DINET6
# Address netstack asks for first over DHCP (QEMU: the target of the `make run` port
# forwards); empty = whatever the server hands out
NETSTACK_PREFERRED_IP ?= 10.0.2.16
NET_CFLAGS += $(if $(NETSTACK_PREFERRED_IP),-DNETSTACK_PREFERRED_IP='"$(NETSTACK_PREFERRED_IP)"')
netstack-ip.$(NETSTACK_PREFERRED_IP):              # changing it rebuilds netstack
	rm -f netstack-ip.* && touch '$@'
net_%.o: $(POSIX)/net/%.c $(POSIX)/net/netstack.h $(POSIX)/net/dhcp.h $(LIBC) netstack-ip.$(NETSTACK_PREFERRED_IP)
	clang $(NET_CFLAGS) -c $< -o $@
net_tsc.o: $(SDDF)/util/arch_timestamp_counter.c $(LIBC)
	clang $(NET_CFLAGS) -c $< -o $@
netstack.elf: net_netstack.o net_host.o net_dhcp.o net_tsc.o fstack/fstack.o $(LIBC)
	$(LD) $(LDFLAGS) net_netstack.o net_host.o net_dhcp.o net_tsc.o fstack/fstack.o \
		--start-group -lmicrokit -Tmicrokit.ld $(LIBC) $(NET_RTLIB) --end-group -o $@
# second sDDF network copier (each one carries its configuration inside the ELF)
netstack_copy.elf: network_copy.elf
	cp $< $@

# --- programs from apps/<name>/*.c -> bin/<name> (in /bin, or in /sbin for SBIN_APPS) ---
SBIN_APPS = init 9pd poweroff $(E2FS_PROGS)
SBIN_LINKS := reboot:poweroff halt:poweroff fsck.ext2:e2fsck mkfs.ext2:mke2fs
# Installed set-user-ID root (they act for the user on root's files: /etc/shadow)
SETUID_APPS := passwd sudo
APPS := $(notdir $(wildcard $(POSIX)/apps/*))
BINS := $(addprefix bin/,$(APPS))
.SECONDEXPANSION:
# qrlog: with Project Nayuki's QR encoder (MIT)
QRCODEGEN := $(TP)/qrcodegen/c
bin/qrlog: $(SYSROOT_READY) $(POSIX)/apps/qrlog/qrlog.c $(QRCODEGEN)/qrcodegen.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(QRCODEGEN) -o $@ $(POSIX)/apps/qrlog/qrlog.c $(QRCODEGEN)/qrcodegen.c
WAYLAND_TP := $(if $(wildcard /work/third_party/libffi-3.4.6),/work/third_party,$(TP))
$(SYSROOT)/lib/libffi.a: $(SYSROOT_READY) $(POSIX)/ports/wayland/build-libffi.sh
	$(POSIX)/ports/wayland/build-libffi.sh $(WAYLAND_TP)/libffi-3.4.6 libffi $(SYSROOT)
$(SYSROOT)/lib/libwayland-server.a: $(SYSROOT)/lib/libffi.a $(POSIX)/ports/wayland/build-wayland.sh
	$(POSIX)/ports/wayland/build-wayland.sh $(WAYLAND_TP)/wayland-1.23.0 wayland $(SYSROOT)
bin/wltest: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a $(POSIX)/apps/wltest/wltest.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wltest/wltest.c -lxdg-shell -lwayland-server -lwayland-client -lffi
bin/compositor: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a font_spleen.h $(wildcard $(POSIX)/apps/compositor/*.c)
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I. -I$(SYSROOT)/include -o $@ $(wildcard $(POSIX)/apps/compositor/*.c) -lxdg-shell -lwayland-server -lffi
bin/wldemo: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a $(POSIX)/apps/wldemo/wldemo.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wldemo/wldemo.c -lxdg-shell -lwayland-client -lffi
bin/wlterm: $(SYSROOT_READY) $(SYSROOT)/lib/libwayland-server.a font_spleen.h $(POSIX)/apps/wlterm/wlterm.c $(POSIX)/console/term.c $(POSIX)/console/keymap.c
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I. -I$(POSIX)/console -I$(SYSROOT)/include -o $@ $(POSIX)/apps/wlterm/wlterm.c $(POSIX)/console/term.c $(POSIX)/console/keymap.c -lxdg-shell -lwayland-client -lffi
bin/%: $(SYSROOT_READY) $$(wildcard $(POSIX)/apps/%/*.c)
	mkdir -p bin
	$(SEL4CC) -O2 -g -Wall -I$(POSIX)/include -o $@ $(wildcard $(POSIX)/apps/$*/*.c)

# --- ported programs ---
# They all depend on $(SYSROOT_READY): if the runtime (libsel4posix.a) or musl changes, they
# are rebuilt and relinked (otherwise they would keep the old runtime inside).
DASH_SRC := $(TP)/dash-0.5.13.5
dash/src/dash: $(SYSROOT_READY) $(POSIX)/ports/dash/build-dash.sh $(POSIX)/ports/dash/mksignames.c
	$(POSIX)/ports/dash/build-dash.sh $(DASH_SRC) dash $(SYSROOT)

# GNU coreutils: a multi-call binary; its programs are symlinked at install time
CU_SRC := $(TP)/coreutils-9.12
coreutils/src/coreutils: $(SYSROOT_READY) $(POSIX)/ports/coreutils/build-coreutils.sh
	$(POSIX)/ports/coreutils/build-coreutils.sh $(CU_SRC) coreutils $(SYSROOT)
coreutils.bin: coreutils/src/coreutils
	llvm-strip -o $@ $<

# ncurses: library in the sysroot (used by zsh and vim) + its programs (clear, tput, reset...)
NC_SRC := $(TP)/ncurses-6.6
NCURSES := ncurses/.built
$(NCURSES): $(SYSROOT_READY) $(POSIX)/ports/ncurses/build-ncurses.sh
	$(POSIX)/ports/ncurses/build-ncurses.sh $(NC_SRC) ncurses $(SYSROOT)
	touch $@
NC_PROGS := clear tput reset tset infocmp tic toe tabs
ncurses/inst/usr/bin/%: $(NCURSES)
	@test -f $@

# zsh (static, modules built into the binary)
ZSH_SRC := $(TP)/zsh-5.9.2
zsh/Src/zsh: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/zsh/build-zsh.sh
	$(POSIX)/ports/zsh/build-zsh.sh $(ZSH_SRC) zsh $(SYSROOT)

# vim (text mode) with a trimmed runtime
VIM_SRC := $(TP)/vim-9.2.1172
vim/src/vim: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/vim/build-vim.sh
	$(POSIX)/ports/vim/build-vim.sh $(VIM_SRC) vim $(SYSROOT)
vim.bin: vim/src/vim
	llvm-strip -o $@ $<

# procps-ng: ps, top, free... read posix_server's /proc (server/procfs.c)
PROCPS_SRC := $(TP)/procps-ng-4.0.7
PROCPS_PROGS := ps top free uptime pgrep pkill pidof watch vmstat pwdx tload
procps/.built: $(NCURSES) $(SYSROOT_READY) $(POSIX)/ports/procps/build-procps.sh
	$(POSIX)/ports/procps/build-procps.sh $(PROCPS_SRC) procps $(SYSROOT)
	mkdir -p procps/bin && for p in $(PROCPS_PROGS); do llvm-strip -o procps/bin/$$p procps/inst/usr/local/bin/$$p; done
	touch $@
$(addprefix procps/bin/,$(PROCPS_PROGS)): procps/.built ;

# curl with HTTPS (mbedTLS in the sysroot) and Mozilla's root certificates
MBEDTLS_SRC := $(TP)/mbedtls-3.6.7
CURL_SRC := $(TP)/curl-8.22.0
CACERT := $(TP)/cacert/cacert.pem
curl/curl/src/curl: $(SYSROOT_READY) $(POSIX)/ports/curl/build-curl.sh
	$(POSIX)/ports/curl/build-curl.sh $(MBEDTLS_SRC) $(CURL_SRC) $(CACERT) curl $(SYSROOT)
curl.bin: curl/curl/src/curl
	llvm-strip -o $@ $<

# socat (and /bin/nc, a script on top of it) and the dropbear ssh client (ssh, scp, dropbearkey)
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

# Everyday GNU tools and less (ports/gnu/build-gnu.sh): sources and "package/program"
GNU_PKGS := grep-3.12 sed-4.10 findutils-4.11.0 diffutils-3.12 tar-1.35 gzip-1.15 less-710 screen-5.0.2
GNU_PROGS := grep/grep grep/egrep grep/fgrep sed/sed findutils/find findutils/xargs \
	     diffutils/cmp diffutils/diff diffutils/diff3 diffutils/sdiff tar/tar \
	     gzip/gzip gzip/gunzip gzip/zcat gzip/zgrep gzip/zless gzip/zmore gzip/zdiff gzip/zcmp less/less \
	     screen/screen
ifeq ($(ARCH),aarch64)
endif
GNU_ARGS_diffutils := gl_cv_func_strcasecmp_works=yes
GNU_ARGS_less := --with-regex=posix LIBS=-lncursesw
# screen: no PAM (sudo and login check passwords themselves); termcap from ncursesw
GNU_ARGS_screen := --disable-pam LIBS=-lncursesw
gnu-%/.built: $(SYSROOT_READY) $(NCURSES) $(POSIX)/ports/gnu/build-gnu.sh
	$(POSIX)/ports/gnu/build-gnu.sh $(TP)/$(filter $*-%,$(GNU_PKGS)) gnu-$* $(SYSROOT) $(GNU_ARGS_$*)
	touch $@
$(foreach n,$(sort $(dir $(GNU_PROGS))),$(eval gnu-$(n)bin/%: gnu-$(n).built ; @test -f $$@))
GNU_BINS := $(foreach p,$(GNU_PROGS),gnu-$(dir $(p))bin/$(notdir $(p)):$(notdir $(p)))

# e2fsprogs: e2fsck (run by /etc/rc when the disk was not cleanly unmounted), mke2fs, tune2fs,
# dumpe2fs, resize2fs, in /sbin; they work on /dev/root (server/vfs.c)
E2FS_SRC := $(TP)/e2fsprogs-1.47.4
E2FS_PROGS := e2fsck mke2fs tune2fs dumpe2fs resize2fs
e2fsprogs/.built: $(SYSROOT_READY) $(POSIX)/ports/e2fsprogs/build-e2fsprogs.sh
	$(POSIX)/ports/e2fsprogs/build-e2fsprogs.sh $(E2FS_SRC) e2fsprogs $(SYSROOT)
	touch $@
$(addprefix e2fsprogs/bin/,$(E2FS_PROGS)): e2fsprogs/.built ;

# sudo: one static binary with the sudoers policy inside; installed set-user-ID root
SUDO_SRC := $(TP)/sudo-1.9.17p2
sudo/.built: $(SYSROOT_READY) $(POSIX)/ports/sudo/build-sudo.sh
	$(POSIX)/ports/sudo/build-sudo.sh $(SUDO_SRC) sudo $(SYSROOT)
	touch $@
sudo/bin/sudo sudo/bin/visudo: sudo/.built ;

EXTRA_BINS := dash/src/dash:dash sudo/bin/sudo:sudo sudo/bin/visudo:visudo coreutils.bin:coreutils zsh/Src/zsh:zsh vim.bin:vim curl.bin:curl \
	      socat.bin:socat dropbear.bin:dropbearmulti $(GNU_BINS) \
	      $(foreach p,$(NC_PROGS),ncurses/inst/usr/bin/$(p):$(p)) \
	      $(foreach p,$(PROCPS_PROGS),procps/bin/$(p):$(p)) \
	      $(foreach p,$(E2FS_PROGS),e2fsprogs/bin/$(p):$(p))
# skarnet.org: skalibs (library) -> execline -> s6 -> s6-rc (ports/skarnet/build-skarnet.sh).
# Their programs go to /bin; execline is one multicall binary plus symlinks (links.txt)
SKARNET_PKGS := skalibs-2.15.1.0 execline-2.9.9.2 s6-2.15.1.0 s6-rc-0.7.0.0
sk_dir = $(TP)/$(firstword $(filter $(1)-%,$(SKARNET_PKGS)))   # s6-% also matches s6-rc
sk-skalibs/.built: $(SYSROOT_READY) $(POSIX)/ports/skarnet/build-skarnet.sh
sk-execline/.built: sk-skalibs/.built
sk-s6/.built: sk-execline/.built
sk-s6-rc/.built: sk-s6/.built
sk-%/.built:
	$(POSIX)/ports/skarnet/build-skarnet.sh $(call sk_dir,$*) sk-$* $(SYSROOT)
	touch $@
SKARNET_BUILT := sk-execline/.built sk-s6/.built sk-s6-rc/.built

# License texts of everything on the disk -> /usr/share/licenses/<project>/ (see THIRD_PARTY.md)
gnu_dir = $(firstword $(subst -, ,$(1)))
LICENSE_FILES := gnu-sel4:$(POSIX)/../../LICENSE gnu-sel4:$(POSIX)/../../THIRD_PARTY.md \
	sel4:$(MICROKIT_SDK)/LICENSES/GPL-2.0-only.txt sel4:$(MICROKIT_SDK)/LICENSES/BSD-2-Clause.txt \
	microkit:$(MICROKIT_SDK)/LICENSES/BSD-2-Clause.txt sddf:$(SDDF)/LICENSES/BSD-2-Clause.txt \
	libvmm:$(LIBVMM)/LICENSES/BSD-2-Clause.txt musl:$(TP)/musl-1.2.6/COPYRIGHT \
	f-stack:$(TP)/f-stack/LICENSE dash:$(TP)/dash-0.5.13.5/COPYING zsh:$(TP)/zsh-5.9.2/LICENCE \
	vim:$(TP)/vim-9.2.1172/LICENSE ncurses:$(TP)/ncurses-6.6/COPYING qrcodegen:$(TP)/qrcodegen/Readme.markdown \
	coreutils:$(TP)/coreutils-9.12/COPYING $(foreach p,$(GNU_PKGS),$(call gnu_dir,$(p)):$(TP)/$(p)/COPYING) \
	less:$(TP)/less-710/LICENSE e2fsprogs:$(E2FS_SRC)/NOTICE e2fsprogs:$(E2FS_SRC)/lib/uuid/COPYING procps-ng:$(TP)/procps-ng-4.0.7/COPYING procps-ng:$(TP)/procps-ng-4.0.7/COPYING.LIB \
	curl:$(TP)/curl-8.22.0/COPYING mbedtls:$(TP)/mbedtls-3.6.7/LICENSE \
	socat:$(TP)/socat-1.8.1.3/COPYING socat:$(TP)/socat-1.8.1.3/COPYING.OpenSSL \
	dropbear:$(TP)/dropbear-2026.94/LICENSE spleen:$(TP)/spleen/LICENSE sudo:$(TP)/sudo-1.9.17p2/LICENSE.md \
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
# Data trees copied to the disk: "source:destination"
# s6-rc service sources (rootfs/etc/s6-rc), compiled at boot by /etc/rc
DATA_TREES := $(POSIX)/rootfs/etc/s6-rc:/etc/s6-rc $(POSIX)/rootfs/usr/share/wayland:/usr/share/wayland \
	      zsh/inst/usr/share/zsh:/usr/share/zsh vim/runtime-min:/usr/share/vim/vim92 curl/ssl:/etc/ssl/certs \
	      licenses:/usr/share/licenses
# Symlinks: "name:target". The coreutils ones come from coreutils/programs.txt
# Linux VM commands available as native ones (bridge, like WSL interop)
LINUX_CMDS := docker
LINKS := sh:dash vi:vim chpasswd:passwd $(foreach c,$(LINUX_CMDS),$(c):linux) \
	 ssh:dropbearmulti dbclient:dropbearmulti scp:dropbearmulti dropbearkey:dropbearmulti dropbear:dropbearmulti
# terminfo: only the terminals in use (the full database has ~1900)
TERMINFO := x/xterm x/xterm-256color x/xterm-color v/vt100 v/vt102 v/vt220 l/linux s/screen s/screen-256color d/dumb a/ansi

# --- system description + sDDF configuration patched into each ELF ---
# Switching consoles (make CONSOLE=serial|graphical) regenerates the system description
CONSOLE ?= graphical
export CONSOLE
console.$(CONSOLE):
	rm -f console.* && touch $@
ifneq ($(ARCH),aarch64)                 # (aarch64's: system-arm.mk)
$(SYSTEM_FILE): $(POSIX)/meta.py $(IMAGES) console.$(CONSOLE)
	PYTHONPATH=$(SDDF)/tools/meta:$$PYTHONPATH python3 $(POSIX)/meta.py --sddf $(SDDF) \
		--board $(MICROKIT_BOARD) --output . --sdf $@
	# large regions (VM RAM, netstack memory) in 2 MiB pages (sdfgen has no option for it)
	sed -i -E 's|(<memory_region name="(guest_ram\|netstack_heap)" size="0x[0-9a-f]+") />|\1 page_size="0x200000" />|' $@
	[ "$(LINUX_VM)" = no ] || grep -q 'name="guest_ram".*page_size' $@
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
	if [ -z "$(LIVE)" ]; then \
	  $(OBJCOPY) --update-section .device_resources=blk_driver_device_resources.data blk_driver.elf && \
	  $(OBJCOPY) --update-section .blk_driver_config=blk_driver.data blk_driver.elf && \
	  $(OBJCOPY) --update-section .blk_virt_config=blk_virt.data blk_virt.elf && \
	  $(OBJCOPY) --update-section .blk_client_config=blk_client_fs_ext2.data fs_ext2.elf && \
	  { [ "$(LINUX_VM)" = no ] || $(OBJCOPY) --update-section .blk_client_config=blk_client_CLIENT_VMM.data client_vmm.elf; } && \
	  $(OBJCOPY) --update-section .device_resources=eth_driver_device_resources.data $(ETH_ELF); \
	fi
	$(OBJCOPY) --update-section .net_driver_config=net_driver.data $(ETH_ELF)
	$(OBJCOPY) --update-section .net_virt_rx_config=net_virt_rx.data network_virt_rx.elf
	$(OBJCOPY) --update-section .net_virt_tx_config=net_virt_tx.data network_virt_tx.elf
	$(OBJCOPY) --update-section .device_resources=timer_driver_device_resources.data timer_driver.elf
	if [ "$(LINUX_VM)" = yes ]; then \
	  $(OBJCOPY) --update-section .net_copy_config=net_copy_vm_net_copier.data network_copy.elf && \
	  $(OBJCOPY) --update-section .timer_client_config=timer_client_CLIENT_VMM.data client_vmm.elf && \
	  $(OBJCOPY) --update-section .serial_client_config=serial_client_CLIENT_VMM.data client_vmm.elf && \
	  $(OBJCOPY) --update-section .net_client_config=net_client_CLIENT_VMM.data client_vmm.elf && \
	  $(OBJCOPY) --update-section .vmm_config=vmm_CLIENT_VMM.data client_vmm.elf; \
	fi
	$(OBJCOPY) --update-section .net_client_config=net_client_netstack.data netstack.elf
	$(OBJCOPY) --update-section .timer_client_config=timer_client_netstack.data netstack.elf
	$(OBJCOPY) --update-section .net_copy_config=net_copy_netstack_net_copier.data netstack_copy.elf
endif

$(IMAGE_FILE) $(REPORT_FILE): $(IMAGES) $(SYSTEM_FILE)
	$(MICROKIT_TOOL) $(SYSTEM_FILE) --search-path . --board $(MICROKIT_BOARD) \
		--config $(MICROKIT_CONFIG) -o $(IMAGE_FILE) -r $(REPORT_FILE)
	[ "$(ARCH)" != x86_64 ] || cp $(BOARD_DIR)/elf/sel4_32.elf .   # x86: the kernel GRUB/QEMU boot

# --- disk: MBR with two partitions ---
#   1: GNU/seL4 ext2 (initial contents: rootfs/)         -> fs_ext2
#   2: the VM's /var/lib/docker (the VM formats it ext4)  -> CLIENT_VMM
# Created only once (persistent). To recreate it: make disk-reset
ifdef LIVE
# Live system: its own disk in the build directory (never disk.img); partition 1 becomes the
# RAM file system inside fs_ext2 (live-part1.img). /etc/test turns the boot into the test battery
DISK := $(BUILD_DIR)/live-disk.img
EXT2_MB := 96
DOCKER_GB := 1
else ifeq ($(PLATFORM),qemu-arm)
# ARM's own disk, next to where disk.img's link points (dev.sh mounts that directory)
DISK := $(dir $(realpath $(POSIX)/disk.img))disk-arm.img
EXT2_MB := 512
DOCKER_GB := 8
else
DISK := $(POSIX)/disk.img
EXT2_MB := 512
DOCKER_GB := 8
endif
# disk.img may be a link to a disk elsewhere (a faster one): the new disk is made where it points
$(DISK):
	set -e; \
	d=$$(readlink -f $@); \
	truncate -s $(EXT2_MB)M part.img; \
	mke2fs -q -F -t ext2 -b 4096 -I 256 -L gnu-sel4 -O ^dir_index,^resize_inode \
		-E root_owner=0:0 -d $(POSIX)/rootfs part.img; \
	truncate -s $$(( 1 + $(EXT2_MB) ))M $$d.tmp; truncate -s +$(DOCKER_GB)G $$d.tmp; \
	printf 'label: dos\nstart=2048, size=%sMiB, type=83\ntype=83\n' $(EXT2_MB) | sfdisk -q $$d.tmp; \
	dd if=part.img of=$$d.tmp bs=1M seek=1 conv=notrunc status=none; \
	if [ -z "$(LIVE)" ] && [ "$(ARCH)" = x86_64 ] && [ -f $(POSIX)/vm/rootfs/out/vm-seed.ext4 ]; then \
		dd if=$(POSIX)/vm/rootfs/out/vm-seed.ext4 of=$$d.tmp bs=1M seek=$$(( 1 + $(EXT2_MB) )) conv=notrunc,sparse status=none; \
		echo "the VM's partition seeded: Alpine and Docker installed (vm/rootfs/out/vm-seed.ext4)"; \
	elif [ -z "$(LIVE)" ] && [ "$(ARCH)" = aarch64 ] && [ -f $(POSIX)/vm/rootfs/out-arm64/vm-seed.ext4 ]; then \
		dd if=$(POSIX)/vm/rootfs/out-arm64/vm-seed.ext4 of=$$d.tmp bs=1M seek=$$(( 1 + $(EXT2_MB) )) conv=notrunc,sparse status=none; \
		echo "the VM's partition seeded: Alpine and Docker installed (vm/rootfs/out-arm64/vm-seed.ext4)"; \
	fi; \
	rm part.img; mv $$d.tmp $$d; \
	echo "disk created: $$d (ext2 $(EXT2_MB) MiB + Docker $(DOCKER_GB) GiB, sparse)"

# --- installs the programs into /bin and the system files (leaving everything else alone) ---
# SYSFILES: files from rootfs/ that the system manages and that are updated on every build
SYSFILES := etc/motd etc/profile etc/rc etc/zshrc etc/zprofile etc/zlogin etc/shells \
	    etc/resolv.conf usr/share/vim/vimrc etc/tests.sh bin/nc bin/testall
# INITFILES: the user's own configuration (accounts, passwords, network): installed only when
# missing, never overwritten ("path:mode"); but always root's with that mode (a disk made by
# mke2fs -d copies the build host's owner: /etc/passwd would belong to uid 1000 = user)
INITFILES := etc/passwd:0644 etc/group:0644 etc/shadow:0600 etc/sudoers:0440 etc/netcfg.conf:0644 etc/hosts:0644
# Everything installed belongs to root (mke2fs -d keeps the build host's owners); the system
# directories get standard modes, and each home directory its user ("name:uid")
HOMES := user:1000
# EXTRA_BINS: ported programs (dash...), as "local/path:name"; LINKS: "name:target"
EXTRA_BINS ?=
LINKS ?=
install.stamp: $(DISK) licenses/.built $(SKARNET_BUILT) $(BINS) $(foreach b,$(EXTRA_BINS),$(firstword $(subst :, ,$(b)))) zsh/Src/zsh vim/src/vim procps/.built \
	       $(addprefix $(POSIX)/rootfs/,$(SYSFILES)) $(addprefix $(POSIX)/rootfs/,$(foreach i,$(INITFILES),$(firstword $(subst :, ,$(i))))) $(shell find $(POSIX)/rootfs/etc/s6-rc -type f)
	set -e; \
	python3 -c 'import fcntl,sys; fcntl.lockf(open(sys.argv[1],"r+b"), fcntl.LOCK_EX | fcntl.LOCK_NB)' $(DISK) 2>/dev/null \
		|| { echo "ERROR: $(DISK) is in use (QEMU running?): close it and run make again"; exit 1; }; \
	part1=$$(python3 -c 'import sys; m=open(sys.argv[1],"rb").read(512); print(int.from_bytes(m[458:462],"little")//2048)' $(DISK)); \
	[ $$part1 -ge $(EXT2_MB) ] || echo "NOTE: the ext2 partition of $(DISK) has $$part1 MiB (new disks: $(EXT2_MB)): make disk-grow"; \
	dd if=$(DISK) of=part.img bs=1M skip=1 count=$$part1 conv=sparse status=none; \
	{ echo "mkdir /sbin"; echo "mkdir /mnt"; echo "mkdir /run"; \
	  for b in $(BINS) $(EXTRA_BINS); do \
	    src=$${b%%:*}; name=$$(basename $${b##*:}); dir=/bin; \
	    case " $(SBIN_APPS) " in *" $$name "*) dir=/sbin;; esac; \
	    mode=0100755; case " $(SETUID_APPS) " in *" $$name "*) mode=0104755;; esac; \
	    echo "rm $$dir/$$name"; echo "write $$src $$dir/$$name"; echo "sif $$dir/$$name mode $$mode"; \
	    echo "sif $$dir/$$name uid 0"; echo "sif $$dir/$$name gid 0"; \
	  done; \
	  for l in $(LINKS); do echo "rm /bin/$${l%%:*}"; echo "symlink /bin/$${l%%:*} $${l##*:}"; done; \
	  for l in $(SBIN_LINKS); do echo "rm /sbin/$${l%%:*}"; echo "symlink /sbin/$${l%%:*} $${l##*:}"; done; \
	  for p in $$(cat coreutils/programs.txt); do echo "rm /bin/$$p"; echo "symlink /bin/$$p coreutils"; done; \
	  for f in $(patsubst %/.built,%/bin/*,$(SKARNET_BUILT)); do name=$$(basename $$f); \
	    echo "rm /bin/$$name"; echo "write $$f /bin/$$name"; echo "sif /bin/$$name mode 0100755"; \
	    echo "sif /bin/$$name uid 0"; echo "sif /bin/$$name gid 0"; done; \
	  echo "mkdir /usr/libexec"; for f in $(patsubst %/.built,%/libexec/*,$(SKARNET_BUILT)); do \
	    [ -f $$f ] || continue; name=$$(basename $$f); echo "rm /usr/libexec/$$name"; \
	    echo "write $$f /usr/libexec/$$name"; echo "sif /usr/libexec/$$name mode 0100755"; done; \
	  cat $(patsubst %/.built,%/links.txt,$(SKARNET_BUILT)) | while read name target; do \
	    echo "rm /bin/$$name"; echo "symlink /bin/$$name $$target"; done; \
	  for d in /usr /usr/share /usr/share/terminfo; do echo "mkdir $$d"; done; \
	  for t in $(TERMINFO); do echo "mkdir /usr/share/terminfo/$${t%%/*}"; \
	    echo "rm /usr/share/terminfo/$$t"; echo "write ncurses/inst/usr/share/terminfo/$$t /usr/share/terminfo/$$t"; done; \
	  for tr in $(DATA_TREES); do src=$${tr%%:*}; dst=$${tr##*:}; echo "mkdir $$(dirname $$dst)"; \
	    (cd $$src && find . -type d | sed "s|^\.|$$dst|; s|^|mkdir |"; \
	     find . -type f | while read f; do f=$${f#./}; echo "rm $$dst/$$f"; echo "write $$src/$$f $$dst/$$f"; done); done; \
	  for f in $(SYSFILES); do echo "rm /$$f"; echo "write $(POSIX)/rootfs/$$f /$$f"; \
	    echo "sif /$$f uid 0"; echo "sif /$$f gid 0"; done; \
	  echo "sif /bin/testall mode 0100755"; \
	  echo "rm /etc/mtab"; echo "symlink /etc/mtab /proc/mounts"; \
	  for i in $(INITFILES); do f=$${i%%:*}; \
	    if debugfs -R "stat /$$f" part.img 2>&1 | grep -q "not found"; then \
	      echo "write $(POSIX)/rootfs/$$f /$$f"; fi; \
	    echo "sif /$$f mode 0100$${i##*:}"; echo "sif /$$f uid 0"; echo "sif /$$f gid 0"; done; \
	} > install.cmds.0; \
	awk '{ print } $$1 == "write" { print "sif " $$3 " uid 0"; print "sif " $$3 " gid 0" } \
	     $$1 == "mkdir" { print "sif " $$2 " uid 0"; print "sif " $$2 " gid 0" }' install.cmds.0 > install.cmds; \
	(cd $(POSIX)/rootfs && find . -mindepth 1 -type d | sed 's|^\.||') | while read d; do \
	  echo "mkdir $$d"; echo "sif $$d uid 0"; echo "sif $$d gid 0"; echo "sif $$d mode 040755"; done >> install.cmds; \
	printf '%s\n' "sif /tmp mode 041777" "sif /dev/shm mode 041777" "sif /root mode 040700" $(foreach h,$(HOMES),"sif /home/$(word 1,$(subst :, ,$(h))) uid $(word 2,$(subst :, ,$(h)))" "sif /home/$(word 1,$(subst :, ,$(h))) gid $(word 2,$(subst :, ,$(h)))" "sif /home/$(word 1,$(subst :, ,$(h))) mode 040700") >> install.cmds; \
	debugfs -w -f install.cmds part.img >/dev/null 2>install.log || { cat install.log; exit 1; }; \
	dd if=part.img of=$(DISK) bs=1M seek=1 conv=notrunc status=none; \
	rm part.img; touch $@; \
	echo "installed in /bin: $(APPS) $(foreach b,$(EXTRA_BINS),$(lastword $(subst :, ,$(b)))) + $$(wc -l < coreutils/programs.txt) coreutils programs"

ifdef LIVE
ifeq ($(PLATFORM),qemu-arm)
# ARM in QEMU: the installed partition as it is (straight to the login; tests with tools/test.py)
live-part1.img: install.stamp
	dd if=$(DISK) of=$@.tmp bs=1M skip=1 count=$(EXT2_MB) status=none && mv $@.tmp $@
else
live-part1.img: install.stamp FORCE
	set -e; \
	dd if=$(DISK) of=$@.tmp bs=1M skip=1 count=$(EXT2_MB) status=none; \
	printf 'live no-net\n' > live-marker; \
	debugfs -w -R "write live-marker /etc/test" $@.tmp >/dev/null 2>&1; \
	printf '%s\n' "$(LIVE_BUILD)" > live-marker; \
	debugfs -w -R "write live-marker /etc/live-build" $@.tmp >/dev/null 2>&1; \
	debugfs -w -R "sif /etc/test uid 0" $@.tmp >/dev/null 2>&1; \
	e2fsck -fy $@.tmp >/dev/null 2>&1 || true; \
	rm -f live-marker; mv $@.tmp $@
endif
endif

all: $(IMAGE_FILE) install.stamp
.PHONY: all sysroot FORCE
FORCE:
