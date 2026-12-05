# GNU/seL4 Cloud: native POSIX + FreeBSD networking on seL4 (x86_64 primary, qemu-arm for future parity)
#
#   make microkit-tool            (host)   Microkit tool with our patch (Rust in Docker)
#   ../../dev.sh make             (Docker) everything -> build/; installs /bin into disk.img
#   make test                     (host)   automated tests in QEMU (headless, serial)
#   make run                      (host)   boots in QEMU+KVM on serial console (quit: Ctrl-a, x)
#   ../../dev.sh make disk-reset  deletes disk.img: it is recreated by the next make
#
# SPDX-License-Identifier: BSD-2-Clause

export DEPS            ?= $(abspath ../..)
export MICROKIT_SDK    ?= $(DEPS)/sdk/microkit-sdk-2.3.1
export PLATFORM        ?= qemu
export PROFILE         ?= dev

ifeq ($(PROFILE),cloud)
RELEASE := 1
endif

ifeq ($(PLATFORM),qemu-arm)
export MICROKIT_BOARD  := qemu_virt_aarch64
else
export MICROKIT_BOARD  := x86_64_generic
endif

ifneq ($(RELEASE),)
export MICROKIT_CONFIG := release
endif

export BUILD_DIR       ?= $(abspath build$(if $(filter-out qemu,$(PLATFORM)),-$(PLATFORM))$(if $(filter cloud,$(PROFILE)),-cloud,$(if $(RELEASE),-release)))
export MICROKIT_CONFIG ?= debug
export MICROKIT_TOOL   := $(DEPS)/third_party/microkit/target/release/microkit
export LIBVMM          ?= $(DEPS)/libvmm
export SDDF            ?= $(LIBVMM)/dep/sddf
export POSIX           := $(abspath .)

IMAGE := $(BUILD_DIR)/loader.img
# Host port forwards: host:8090 -> native GNU/seL4 (10.0.2.16):8080, host:2223 -> sshd:22.
# Bound to 127.0.0.1: a development disk has known accounts, so it is not reachable from the LAN
HOSTFWD ?= hostfwd=tcp:127.0.0.1:8090-10.0.2.16:8080,hostfwd=tcp:127.0.0.1:2223-10.0.2.16:22

all: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR) all

image: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR) loader.img

only: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR) $(T)

$(BUILD_DIR)/Makefile: system.mk
	mkdir -p $(BUILD_DIR)
	cp system.mk $@

microkit-tool:
	microkit/build-tool.sh

export CONSOLE ?= $(if $(filter desktop,$(PROFILE)),graphical,serial)
# The screen: none with the serial console; a window with the graphical one (tools/web/run.sh
# passes VNC instead)
ifeq ($(CONSOLE),graphical)
DISPLAY_OPTS ?= -display gtk -vga none -device bochs-display,addr=0x5
else
DISPLAY_OPTS ?= -nographic
endif
SERIAL_OPTS ?= -serial mon:stdio

run:
	@test -f $(IMAGE) || { echo "Missing $(IMAGE): build with ../../dev.sh make"; exit 1; }
ifeq ($(PLATFORM),qemu-arm)
	qemu-system-aarch64 -machine virt,virtualization=on -cpu cortex-a57 -m 2G -nographic $(SERIAL_OPTS) \
		-device loader,file=$(IMAGE),addr=0x70000000,cpu-num=0 \
		-global virtio-mmio.force-legacy=false \
		-drive file=$(dir $(realpath disk.img))disk-arm.img,format=raw,if=none,id=hd \
		-device virtio-blk-device,drive=hd,bus=virtio-mmio-bus.1 \
		-netdev user,id=net0,$(HOSTFWD) -device virtio-net-device,netdev=net0,bus=virtio-mmio-bus.0
else
	qemu-system-x86_64 -machine q35 -accel kvm \
		-cpu host,host-phys-bits=off,phys-bits=39,+fsgsbase,+pdpe1gb,+xsaveopt,+xsave,+vme,+invtsc \
		-kernel $(BUILD_DIR)/sel4_32.elf -initrd $(IMAGE) -m 4G $(DISPLAY_OPTS) $(SERIAL_OPTS) \
		-drive file=disk.img,format=raw,if=none,id=hd -device virtio-blk-pci,drive=hd,addr=0x3.0 \
		-netdev user,id=net0,$(HOSTFWD) -device virtio-net-pci,netdev=net0,addr=0x4.0
endif

test:
	@test -f $(IMAGE) || { echo "Missing $(IMAGE): build with ../../dev.sh make"; exit 1; }
	tools/test.py $(if $(NO_NET),--no-net) $(if $(SLOW),--slow) $(if $(ONLY),--only $(ONLY))

disk-grow:
	tools/disk-grow.py
