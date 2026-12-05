# SPDX-License-Identifier: BSD-2-Clause
# Generates the GNU/seL4 Cloud system description (gnu-sel4.system) and the sDDF configuration.
#
#   console (COM1) ── serial_virt_rx/tx ── posix_server ── processes (created from untyped)
#                                               │ PPC
#                                            fs_ext2 ── blk_virt ── blk_driver (virtio-blk)
#   net (virtio-net) ── net_virt_rx/tx ── netstack_copy ── netstack (FreeBSD TCP/IP) ── posix_server
#
# Usage: meta.py --sddf <sddf> --board x86_64_generic --output <dir> --sdf gnu-sel4.system
import argparse
import os
import re
from sdfgen import SystemDescription, Sddf, DeviceTree
from board import BOARDS, add_x86_hpet

ProtectionDomain = SystemDescription.ProtectionDomain
MemoryRegion = SystemDescription.MemoryRegion
Map = SystemDescription.Map
Channel = SystemDescription.Channel
IrqIoapic = SystemDescription.IrqIoapic

# ---- native GNU/seL4 (must match include/sel4posix/*.h and server/server.h) ----
PROC_SLOTS = 128                      # PROC_SLOTS in procmem.h: scheduling contexts in the pool
SERVER_FS_CHANNEL_ID = 21             # FS_CH
SERVER_NET_CHANNEL_ID = 23            # NET_CH in server/server.h
NETSTACK_SERVER_CHANNEL_ID = 50       # SERVER_CH in net/netstack.c
SERVER_LEASE_CHANNEL_ID = 24          # NET_LEASE_CH in server/server.h (DHCP lease notification)
NETSTACK_LEASE_CHANNEL_ID = 51        # LEASE_CH in net/netstack.c
SERVER_FBCON_CHANNEL_ID = 25          # FBCON_CH in server/server.h
FBCON_SERVER_CHANNEL_ID = 12          # SERVER_CH in console/fbcon.c
NET_BUF_SIZE = 0x1_0000               # NET_BUF_SIZE in include/sel4posix/net_protocol.h
FS_BUF_SIZE = 0x10_0000              # FS_BUF_SIZE in fs_protocol.h: 1 MiB
FS_CACHE_SIZE = 0x200_0000            # 32 MiB: sDDF data region, fs_ext2 cache
NETSTACK_HEAP_SIZE = 0x400_0000       # NETSTACK_HEAP_SIZE in net/netstack.h

# posix_server's root CSpace for the memory manager (= SRV_* in procmem.h).
SRV_ROOT_CNODE_SLOT = 1
SRV_POOL_SLOT = 2
SRV_POOL_SIZES = [0x2000_0000, 0x1000_0000]                  # 512 + 256 MiB
SRV_ASID_POOL_SLOT = 5
SRV_TCB_SLOT = 6
SRV_EP_SLOT = 7
SRV_SCHED_POOL_SLOT = 8

# ---- QEMU q35 devices (fixed PCI slots) ----
BLK_BAR, BLK_IRQ = 0x70_0000_0000, 11
NET_BAR, NET_IRQ = 0x70_0000_4000, 10
VIRTIO_BLK_REQUESTS_PADDR = 0x5FDF_0000
VIRTIO_BLK_METADATA_PADDR = 0x5FFF_0000
VIRTIO_NET_VQUEUES_PADDR = 0x7A00_0000

RTC_PL031_PADDR = 0x0901_0000         # ARM64 PL031 RTC (deferred parity)

# Console: "graphical" (screen + PS/2 keyboard and mouse, console/fbcon.c) or "serial" (UART COM1).
# Both are the sDDF "serial driver": the rest of the system does not change. PROFILE=desktop
# is graphical by default, every other profile (cloud, dev) serial; make CONSOLE=... overrides.
CONSOLE = os.environ.get("CONSOLE", "graphical" if os.environ.get("PROFILE") == "desktop" else "serial")
# bochs-display screen in slot 5 (make run): BAR0 framebuffer, BAR2 registers
FB_PADDR, FB_SIZE = 0xFD00_0000, 0x40_0000            # 1280x800x32 fits in 4 MiB
FB_REGS_PADDR = 0xFEBC_A000
KBD_IRQ_CH = 10                       # KBD_IRQ_CH in console/fbcon.c
MOUSE_IRQ_CH = 11                     # MOUSE_IRQ_CH in console/fbcon.c


def add_region(sdf, pd, name, size, paddr, vaddr, cached):
    mr = MemoryRegion(sdf, name, size, paddr=paddr)
    sdf.add_mr(mr)
    pd.add_map(Map(mr, vaddr, "rw", cached=cached))


def server_cspace(sdf, extra="", smc=False):
    """System description with posix_server's own CSpace (<cspace> in modified Microkit)."""
    # SMP_CORES=N (an smp-* MICROKIT_CONFIG): processes spread over N cores (microkit/0003)
    n_cores = int(os.environ.get("SMP_CORES", "1"))
    cores = f' cores="{n_cores}"' if n_cores > 1 else ''
    caps = [f'<cap_cnode slot="{SRV_ROOT_CNODE_SLOT}" pd="posix_server" />']
    caps += [f'<cap_untyped slot="{SRV_POOL_SLOT + i}" size="{size:#x}" />' for i, size in enumerate(SRV_POOL_SIZES)]
    caps += [f'<cap_asid_pool slot="{SRV_ASID_POOL_SLOT}" />',
             f'<cap_tcb slot="{SRV_TCB_SLOT}" pd="posix_server" />',
             f'<cap_endpoint slot="{SRV_EP_SLOT}" pd="posix_server" />',
             f'<cap_sched_pool slot="{SRV_SCHED_POOL_SLOT}" count="{PROC_SLOTS}"{cores} />']
    xml, n = re.subn(
        r'(<protection_domain name="posix_server"[^>]*)>',
        lambda m: m.group(1) + (' smc="true"' if smc else '') + ">\n        <cspace>" + "".join(caps) + "</cspace>" + extra,
        sdf.render(),
    )
    assert n == 1
    return xml


def generate_arm(sdf, sdf_file, output_dir, board, dtb):
    """ARM64 system description (kept for future parity)."""
    serial_driver = ProtectionDomain("serial_driver", "serial_driver.elf", priority=200)
    serial_virt_tx = ProtectionDomain("serial_virt_tx", "serial_virt_tx.elf", priority=199)
    serial_virt_rx = ProtectionDomain("serial_virt_rx", "serial_virt_rx.elf", priority=199, stack_size=0x2000)
    timer_driver = ProtectionDomain("timer_driver", "timer_driver.elf", priority=254)
    blk_driver = ProtectionDomain("blk_driver", "blk_driver.elf", priority=200, stack_size=0x2000)
    blk_virt = ProtectionDomain("blk_virt", "blk_virt.elf", priority=199, stack_size=0x2000)
    fs = ProtectionDomain("fs_ext2", "fs_ext2.elf", priority=160, stack_size=0x8000)
    server = ProtectionDomain("posix_server", "posix_server.elf", priority=150, stack_size=0x10000)
    eth_driver = ProtectionDomain("eth_driver", "eth_driver.elf", priority=195, budget=100, period=400)
    net_virt_tx = ProtectionDomain("net_virt_tx", "network_virt_tx.elf", priority=194, budget=20000)
    net_virt_rx = ProtectionDomain("net_virt_rx", "network_virt_rx.elf", priority=193)
    netstack = ProtectionDomain("netstack", "netstack.elf", priority=155, stack_size=0x40000)
    netstack_copier = ProtectionDomain("netstack_net_copier", "netstack_copy.elf", priority=192, budget=20000)
    netstack_heap = MemoryRegion(sdf, "netstack_heap", NETSTACK_HEAP_SIZE)
    sdf.add_mr(netstack_heap)
    netstack.add_map(Map(netstack_heap, 0x20_0000_0000, "rw", setvar_vaddr="netstack_heap"))

    fs_buf = MemoryRegion(sdf, "fs_buf", FS_BUF_SIZE)
    sdf.add_mr(fs_buf)
    server.add_map(Map(fs_buf, 0x3100_0000, "rw", setvar_vaddr="fs_buf"))
    fs.add_map(Map(fs_buf, 0x3100_0000, "rw", setvar_vaddr="fs_buf"))

    net_buf = MemoryRegion(sdf, "net_buf", NET_BUF_SIZE)
    sdf.add_mr(net_buf)
    server.add_map(Map(net_buf, 0x3300_0000, "rw", setvar_vaddr="net_buf"))
    netstack.add_map(Map(net_buf, 0x10_0000_0000, "rw", setvar_vaddr="net_buf"))

    rtc = MemoryRegion(sdf, "rtc", 0x1000, paddr=RTC_PL031_PADDR)
    sdf.add_mr(rtc)
    server.add_map(Map(rtc, 0x3400_0000, "r", cached=False, setvar_vaddr="rtc_base"))

    for pd in (serial_driver, serial_virt_tx, serial_virt_rx, timer_driver, blk_driver, blk_virt, fs, server,
               eth_driver, net_virt_tx, net_virt_rx, netstack, netstack_copier):
        sdf.add_pd(pd)
    sdf.add_channel(Channel(server, fs, a_id=SERVER_FS_CHANNEL_ID, pp_a=True))
    sdf.add_channel(Channel(server, netstack, a_id=SERVER_NET_CHANNEL_ID, b_id=NETSTACK_SERVER_CHANNEL_ID, pp_a=True))
    sdf.add_channel(Channel(server, netstack, a_id=SERVER_LEASE_CHANNEL_ID, b_id=NETSTACK_LEASE_CHANNEL_ID))

    timer_system = Sddf.Timer(sdf, dtb.node(board.timer), timer_driver)
    timer_system.add_client(server)
    timer_system.add_client(netstack)
    serial = Sddf.Serial(sdf, dtb.node(board.serial), serial_driver, serial_virt_tx,
                         virt_rx=serial_virt_rx, enable_color=False,
                         begin_str="GNU/seL4 Cloud on ARM64\r\n")
    serial.add_client(server)
    blk = Sddf.Blk(sdf, dtb.node(board.blk), blk_driver, blk_virt)
    blk.add_client(fs, partition=0, data_size=FS_CACHE_SIZE)
    net = Sddf.Net(sdf, dtb.node(board.ethernet), eth_driver, net_virt_tx, net_virt_rx)
    net.add_client_with_copier(netstack, netstack_copier, mac_addr="02:5e:14:00:00:10")
    for system in (serial, timer_system, blk, net):
        assert system.connect()
        assert system.serialise_config(output_dir)
    extra = '\n        <map mr="blk_client_fs_ext2_data" vaddr="0x40000000" perms="rw" setvar_vaddr="fs_cache" />'
    with open(f"{output_dir}/{sdf_file}", "w+") as f:
        f.write(server_cspace(sdf, extra, smc=True))


def generate(sdf, sdf_file, output_dir):
    # ---- console (serial COM1) ----
    serial_virt_tx = ProtectionDomain("serial_virt_tx", "serial_virt_tx.elf", priority=199)
    serial_virt_rx = ProtectionDomain("serial_virt_rx", "serial_virt_rx.elf", priority=199, stack_size=0x2000)
    if CONSOLE == "graphical":
        serial_driver = ProtectionDomain("fbcon", "fbcon.elf", priority=200, stack_size=0x4000)
        fb = MemoryRegion(sdf, "fb", FB_SIZE, paddr=FB_PADDR)
        sdf.add_mr(fb)
        serial_driver.add_map(Map(fb, 0x4000_0000, "rw", setvar_vaddr="fb_base"))
        fbcon_ipc = MemoryRegion(sdf, "fbcon_ipc", 0x1000)
        sdf.add_mr(fbcon_ipc)
        serial_driver.add_map(Map(fbcon_ipc, 0x5020_0000, "rw", setvar_vaddr="fb_ipc_vaddr"))
        fb_regs = MemoryRegion(sdf, "fb_regs", 0x1000, paddr=FB_REGS_PADDR)
        sdf.add_mr(fb_regs)
        serial_driver.add_map(Map(fb_regs, 0x5000_0000, "rw", cached=False, setvar_vaddr="fb_regs"))
        serial_driver.add_ioport(SystemDescription.IoPort(0x60, 1, 0))   # i8042: data
        serial_driver.add_ioport(SystemDescription.IoPort(0x64, 1, 1))   # i8042: status/commands
        serial_driver.add_irq(IrqIoapic(0, 1, 3, id=KBD_IRQ_CH))         # keyboard: IRQ 1
        serial_driver.add_irq(IrqIoapic(0, 12, 4, id=MOUSE_IRQ_CH))      # PS/2 mouse: IRQ 12
    else:
        serial_driver = ProtectionDomain("serial_driver", "serial_driver.elf", priority=200)
        serial_driver.add_ioport(SystemDescription.IoPort(0x3F8, 8, 0))  # COM1
        serial_driver.add_irq(IrqIoapic(0, 4, 0, id=1))

    # ---- disk (virtio-blk) ----
    blk_driver = ProtectionDomain("blk_driver", "blk_driver.elf", priority=200, stack_size=0x2000)
    blk_virt = ProtectionDomain("blk_virt", "blk_virt.elf", priority=199, stack_size=0x2000)
    add_region(sdf, blk_driver, "virtio_requests", 0x10000, VIRTIO_BLK_REQUESTS_PADDR, 0x2020_0000, True)
    add_region(sdf, blk_driver, "virtio_metadata", 0x10000, VIRTIO_BLK_METADATA_PADDR, 0x2021_0000, True)
    add_region(sdf, blk_driver, "virtio_blk_regs", 0x4000, BLK_BAR, 0x6000_0000, False)
    blk_driver.add_irq(IrqIoapic(ioapic_id=0, pin=BLK_IRQ, vector=2, id=17,
                                 trigger=IrqIoapic.Trigger.LEVEL, polarity=IrqIoapic.Polarity.ACTIVELOW))

    # ---- network (virtio-net) ----
    eth_driver = ProtectionDomain("eth_driver", "eth_driver.elf", priority=195, budget=100, period=400)
    net_virt_tx = ProtectionDomain("net_virt_tx", "network_virt_tx.elf", priority=194, budget=20000)
    net_virt_rx = ProtectionDomain("net_virt_rx", "network_virt_rx.elf", priority=193)
    add_region(sdf, eth_driver, "hw_net_rings", 0x10000, VIRTIO_NET_VQUEUES_PADDR, 0x7000_0000, False)
    add_region(sdf, eth_driver, "virtio_net_regs", 0x4000, NET_BAR, 0x6000_0000, False)
    eth_driver.add_irq(IrqIoapic(ioapic_id=0, pin=NET_IRQ, vector=1, id=16,
                                 trigger=IrqIoapic.Trigger.LEVEL, polarity=IrqIoapic.Polarity.ACTIVELOW))

    # ---- native GNU/seL4 (fs_ext2 + posix_server) ----
    fs = ProtectionDomain("fs_ext2", "fs_ext2.elf", priority=160, stack_size=0x8000)
    server = ProtectionDomain("posix_server", "posix_server.elf", priority=150, stack_size=0x10000)
    server.add_ioport(SystemDescription.IoPort(0x70, 2, 0))       # CMOS clock
    server.add_ioport(SystemDescription.IoPort(0x604, 2, 1))      # ACPI PM1a poweroff (q35)
    server.add_ioport(SystemDescription.IoPort(0xCF9, 1, 2))      # reset control (reboot)

    fs_buf = MemoryRegion(sdf, "fs_buf", FS_BUF_SIZE)
    sdf.add_mr(fs_buf)
    server.add_map(Map(fs_buf, 0x3100_0000, "rw", setvar_vaddr="fs_buf"))
    fs.add_map(Map(fs_buf, 0x3100_0000, "rw", setvar_vaddr="fs_buf"))
    if CONSOLE == "graphical":
        server.add_map(Map(fb, 0x4200_0000, "rw", setvar_vaddr="fb_base"))
        server.add_map(Map(fbcon_ipc, 0x3410_0000, "rw", setvar_vaddr="fb_ipc_vaddr"))
        sdf.add_channel(Channel(server, serial_driver, a_id=SERVER_FBCON_CHANNEL_ID, b_id=FBCON_SERVER_CHANNEL_ID))

    # ---- native networking (FreeBSD TCP/IP stack) ----
    netstack = ProtectionDomain("netstack", "netstack.elf", priority=155, stack_size=0x40000)
    netstack_copier = ProtectionDomain("netstack_net_copier", "netstack_copy.elf", priority=192, budget=20000)
    netstack_heap = MemoryRegion(sdf, "netstack_heap", NETSTACK_HEAP_SIZE)
    sdf.add_mr(netstack_heap)
    netstack.add_map(Map(netstack_heap, 0x20_0000_0000, "rw", setvar_vaddr="netstack_heap"))
    net_buf = MemoryRegion(sdf, "net_buf", NET_BUF_SIZE)
    sdf.add_mr(net_buf)
    server.add_map(Map(net_buf, 0x3300_0000, "rw", setvar_vaddr="net_buf"))
    netstack.add_map(Map(net_buf, 0x10_0000_0000, "rw", setvar_vaddr="net_buf"))

    # ---- timer ----
    timer_driver = ProtectionDomain("timer_driver", "timer_driver.elf", priority=254)
    timer_system = Sddf.Timer(sdf, None, timer_driver)
    timer_system.add_client(server)
    timer_system.add_client(netstack)
    add_x86_hpet(sdf, timer_driver)
    ticker = ProtectionDomain("timer_ticker", "timer_ticker.elf", priority=253, budget=100, period=1000)
    timer_next = MemoryRegion(sdf, "timer_next", 0x1000)
    sdf.add_mr(timer_next)
    timer_driver.add_map(Map(timer_next, 0x5100_0000, "rw", setvar_vaddr="timer_next"))
    ticker.add_map(Map(timer_next, 0x5100_0000, "r", setvar_vaddr="timer_next"))

    for pd in (serial_driver, serial_virt_tx, serial_virt_rx, blk_driver, blk_virt,
               eth_driver, net_virt_tx, net_virt_rx, fs, server,
               timer_driver, ticker, netstack, netstack_copier):
        sdf.add_pd(pd)
    sdf.add_channel(Channel(ticker, timer_driver, a_id=0, b_id=60))
    sdf.add_channel(Channel(server, fs, a_id=SERVER_FS_CHANNEL_ID, pp_a=True))
    sdf.add_channel(Channel(server, netstack, a_id=SERVER_NET_CHANNEL_ID, b_id=NETSTACK_SERVER_CHANNEL_ID, pp_a=True))
    sdf.add_channel(Channel(server, netstack, a_id=SERVER_LEASE_CHANNEL_ID, b_id=NETSTACK_LEASE_CHANNEL_ID))

    # ---- sDDF subsystems ----
    serial = Sddf.Serial(sdf, None, serial_driver, serial_virt_tx, virt_rx=serial_virt_rx,
                         enable_color=False, begin_str="GNU/seL4 Cloud\r\n")
    serial.add_client(server)

    blk = Sddf.Blk(sdf, None, blk_driver, blk_virt)
    blk.add_client(fs, partition=0, data_size=FS_CACHE_SIZE)

    net = Sddf.Net(sdf, None, eth_driver, net_virt_tx, net_virt_rx)
    net.add_client_with_copier(netstack, netstack_copier, mac_addr="02:5e:14:00:00:10")

    for system in (serial, timer_system, blk, net):
        assert system.connect()
        assert system.serialise_config(output_dir)

    extra = '\n        <map mr="blk_client_fs_ext2_data" vaddr="0x40000000" perms="rw" setvar_vaddr="fs_cache" />'
    with open(f"{output_dir}/{sdf_file}", "w+") as f:
        f.write(server_cspace(sdf, extra))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--sddf", required=True)
    parser.add_argument("--board", required=True, choices=[b.name for b in BOARDS])
    parser.add_argument("--output", required=True)
    parser.add_argument("--sdf", required=True)
    parser.add_argument("--dtb", help="the machine's device tree (ARM)")
    args = parser.parse_args()

    board = next(filter(lambda b: b.name == args.board, BOARDS))
    if board.arch == SystemDescription.Arch.AARCH64:
        with open(args.dtb, "rb") as f:
            dtb = DeviceTree(f.read())
        sdf = SystemDescription(board.arch, board.paddr_top)
        Sddf(args.sddf)
        generate_arm(sdf, args.sdf, args.output, board, dtb)
        raise SystemExit(0)
    sdf = SystemDescription(board.arch, 0x5000_0000)
    Sddf(args.sddf)
    generate(sdf, args.sdf, args.output)
