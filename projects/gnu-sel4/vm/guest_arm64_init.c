/*
 * ARM64 guest initialization for CLIENT_VMM on qemu_virt_aarch64 (virtio-mmio).
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stddef.h>
#include <stdint.h>
#include <microkit.h>
#include <libvmm/libvmm.h>
#include <sddf/serial/queue.h>
#include <sddf/serial/config.h>
#include <sddf/blk/queue.h>
#include <sddf/blk/config.h>
#include <sddf/network/queue.h>
#include <sddf/network/config.h>
#include "guest_arch_init.h"
#include "virtio_vsock.h"

#define GUEST_RAM_START_GPA 0x40000000
#define VSOCK_MMIO_BASE     0x170000
#define VSOCK_MMIO_SIZE     0x200
#define VSOCK_MMIO_IRQ      (45 + 32)   /* SPI 45 -> GIC IRQ 77 (matches client_arm64.dts) */

extern serial_client_config_t serial_config;
extern blk_client_config_t blk_config;
extern net_client_config_t net_config;
extern vmm_config_t vmm_config;

extern char _guest_kernel_image[];
extern char _guest_kernel_image_end[];
extern char _guest_dtb_image[];
extern char _guest_dtb_image_end[];
extern char _guest_initrd_image[];
extern char _guest_initrd_image_end[];

extern struct virtio_console_device virtio_console;
extern struct virtio_blk_device virtio_blk;
extern struct virtio_net_device virtio_net;

extern serial_queue_handle_t serial_rx_queue;
extern serial_queue_handle_t serial_tx_queue;
extern serial_queue_handle_t bridge_rx, bridge_tx;
extern struct virtio_vsock_device bridge_vsock;
extern blk_queue_handle_t blk_queue;
extern net_queue_handle_t net_rx_queue;
extern net_queue_handle_t net_tx_queue;

static uintptr_t kernel_pc;

bool guest_arch_init(void)
{
    arch_guest_init_t args = {
        .num_vcpus = 1,
        .num_guest_ram_regions = 1,
        .guest_ram_regions = { (struct guest_ram_region) {
            .gpa_start = GUEST_RAM_START_GPA, .size = vmm_config.ram_size, .vmm_vaddr = (void *)vmm_config.ram } },
        .pci_init.mmio_aperature_size = 0,
    };
    if (!guest_init(args)) {
        LOG_VMM_ERR("Failed to initialise ARM64 guest\n");
        return false;
    }

    size_t kernel_size = _guest_kernel_image_end - _guest_kernel_image;
    size_t dtb_size = _guest_dtb_image_end - _guest_dtb_image;
    size_t initrd_size = _guest_initrd_image_end - _guest_initrd_image;
    kernel_pc = linux_setup_images(GUEST_RAM_START_GPA, (uintptr_t)_guest_kernel_image, kernel_size,
                                   (uintptr_t)_guest_dtb_image, vmm_config.dtb, dtb_size,
                                   (uintptr_t)_guest_initrd_image, vmm_config.initrd, initrd_size);
    if (!kernel_pc) {
        LOG_VMM_ERR("Failed to initialise ARM64 guest images\n");
        return false;
    }
    return true;
}

bool virtio_arch_init(void)
{
    int console_idx = -1, blk_idx = -1, net_idx = -1;
    for (int i = 0; i < vmm_config.num_virtio_mmio_devices; i++) {
        switch (vmm_config.virtio_mmio_devices[i].type) {
        case VIRTIO_DEVICE_ID_CONSOLE: console_idx = i; break;
        case VIRTIO_DEVICE_ID_BLOCK:   blk_idx = i; break;
        case VIRTIO_DEVICE_ID_NET:     net_idx = i; break;
        }
    }
    if (console_idx < 0 || blk_idx < 0 || net_idx < 0) {
        LOG_VMM_ERR("Missing virtio-mmio devices in vmm_config (%d)\n", vmm_config.num_virtio_mmio_devices);
        return false;
    }

    if (!virtio_mmio_console_init(
            &virtio_console, vmm_config.virtio_mmio_devices[console_idx].base,
            vmm_config.virtio_mmio_devices[console_idx].size,
            ARM_GIC_IRQ_ROUTE(GUEST_BOOT_VCPU_ID, vmm_config.virtio_mmio_devices[console_idx].irq),
            &serial_rx_queue, &serial_tx_queue, serial_config.tx.id, serial_config.rx.id)) {
        LOG_VMM_ERR("Failed to init virtio-mmio console\n");
        return false;
    }

    if (!virtio_mmio_vsock_init(
            &bridge_vsock, VSOCK_MMIO_BASE, VSOCK_MMIO_SIZE,
            ARM_GIC_IRQ_ROUTE(GUEST_BOOT_VCPU_ID, VSOCK_MMIO_IRQ),
            &bridge_rx, &bridge_tx, BRIDGE_CH)) {
        LOG_VMM_ERR("Failed to init virtio-mmio vsock\n");
        return false;
    }

#ifndef NO_VM_DISK
    blk_storage_info_t *storage_info = blk_config.virt.storage_info.vaddr;
    if (!virtio_mmio_blk_init(
            &virtio_blk, vmm_config.virtio_mmio_devices[blk_idx].base,
            vmm_config.virtio_mmio_devices[blk_idx].size,
            ARM_GIC_IRQ_ROUTE(GUEST_BOOT_VCPU_ID, vmm_config.virtio_mmio_devices[blk_idx].irq),
            (uintptr_t)blk_config.data.vaddr, blk_config.data.size, storage_info, &blk_queue,
            blk_config.virt.num_buffers, blk_config.virt.id)) {
        LOG_VMM_ERR("Failed to init virtio-mmio blk\n");
        return false;
    }
#endif

    if (!virtio_mmio_net_init(
            &virtio_net, vmm_config.virtio_mmio_devices[net_idx].base,
            vmm_config.virtio_mmio_devices[net_idx].size,
            ARM_GIC_IRQ_ROUTE(GUEST_BOOT_VCPU_ID, vmm_config.virtio_mmio_devices[net_idx].irq),
            &net_rx_queue, &net_tx_queue, (uintptr_t)net_config.rx_data.vaddr,
            (uintptr_t)net_config.tx_data.vaddr, net_config.rx.id, net_config.tx.id,
            net_config.mac_addr.addr, false)) {
        LOG_VMM_ERR("Failed to init virtio-mmio net\n");
        return false;
    }
    return true;
}

bool guest_arch_start(void)
{
    return guest_start(kernel_pc, vmm_config.dtb, vmm_config.initrd);
}
