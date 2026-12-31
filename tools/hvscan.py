"""List the kernel calls and LV1 hypercalls in a decrypted ps2_netemu ELF.

Usage: python hvscan.py <elf>

Main code reaches LV1 through its own kernel: li r11,N; oris r11,r11,0x8000; sc 0.
Names come from the public Linux PS3 port; "?" means Linux does not name that call.
"""
import collections
import struct
import sys

NAMES = {
    0: "allocate_memory",
    1: "write_htab_entry",
    2: "construct_virtual_address_space",
    7: "select_virtual_address_space",
    9: "pause",
    15: "put_iopte",
    18: "construct_event_receive_port",
    27: "end_of_interrupt",
    28: "connect_irq_plug",
    57: "construct_logical_spe",
    61: "set_spe_interrupt_mask",
    66: "clear_spe_interrupt_status",
    67: "get_spe_interrupt_status",
    69: "get_logical_ppe_id",
    73: "set_interrupt_mask",
    74: "get_logical_partition_id",
    78: "get_spe_irq_outlet",
    91: "read_repository_node",
    95: "read_htab_entries",
    116: "allocate_io_segment",
    120: "construct_io_irq_outlet",
    140: "construct_lpm",
    141: "destruct_lpm",
    142: "start_lpm",
    143: "stop_lpm",
    144: "copy_lpm_trace_buffer",
    145: "add_lpm_event_bookmark",
    146: "delete_lpm_event_bookmark",
    147: "set_lpm_interrupt_mask",
    148: "get_lpm_interrupt_status",
    149: "set_lpm_general_control",
    150: "set_lpm_interval",
    151: "set_lpm_trigger_control",
    152: "set_lpm_counter_control",
    153: "set_lpm_group_control",
    154: "set_lpm_debug_bus_control",
    155: "set_lpm_counter",
    156: "set_lpm_signal",
    157: "set_lpm_spr_trigger",
    162: "read_virtual_uart",
    163: "write_virtual_uart",
    164: "set_virtual_uart_param",
    165: "get_virtual_uart_param",
    166: "configure_virtual_uart_irq",
    170: "open_device",
    171: "close_device",
    172: "map_device_mmio_region",
    174: "allocate_device_dma_region",
    175: "free_device_dma_region",
    176: "map_device_dma_region",
    177: "unmap_device_dma_region",
    197: "connect_interrupt_event_receive_port",
    207: "enable_logical_spe",
    210: "gpu_open",
    212: "gpu_device_map",
    214: "gpu_memory_allocate",
    217: "gpu_context_allocate",
    221: "gpu_context_iomap",
    225: "gpu_context_attribute",
    227: "gpu_context_intr",
    228: "gpu_attribute",
    245: "storage_read",
    246: "storage_write",
    248: "storage_send_device_command",
    249: "storage_get_async_status",
    255: "panic",
}


def main():
    blob = open(sys.argv[1], "rb").read()
    phoff = struct.unpack(">Q", blob[0x20:0x28])[0]
    count = struct.unpack(">H", blob[0x38:0x3A])[0]
    found = collections.defaultdict(list)
    for i in range(count):
        kind, flags, off, va, _pa, fsize, _ms, _al = struct.unpack(
            ">IIQQQQQQ", blob[phoff + i * 0x38:phoff + (i + 1) * 0x38])
        if kind != 1 or not flags & 1:
            continue
        words = struct.unpack(">%dI" % (fsize // 4), blob[off:off + fsize // 4 * 4])
        for at, word in enumerate(words):
            if word not in (0x44000002, 0x44000022):
                continue
            number, high = None, 0
            for back in range(1, min(24, at + 1)):
                prev = words[at - back]
                if prev >> 16 == 0x656B:                   # oris r11,r11,high
                    high = (prev & 0xFFFF) << 16
                elif prev >> 16 == 0x3960:                 # li r11,low
                    number = prev & 0xFFFF | high
                    break
                elif prev >> 26 == 18 or prev == 0x4E800020:
                    break
            if number is None:
                key = (2, 0)
            elif word == 0x44000022 or number & 0x80000000:
                key = (1, number & 0x7FFFFFFF)
            else:
                key = (0, number)
            found[key].append(va + at * 4)
    for (group, number), sites in sorted(found.items()):
        label = ("kernel call %#x" % number, "LV1 %d %s" % (number, NAMES.get(number, "?")),
                 "number not resolved")[group]
        print("%-46s %3d  %s" % (label, len(sites), " ".join(hex(a) for a in sites[:6])))


if __name__ == "__main__":
    main()
