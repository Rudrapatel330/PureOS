// ---- PCI Configuration Space Access FFI ----
extern "C" {
    fn pci_config_read_dword(bus: u8, slot: u8, func: u8, offset: u8) -> u32;
    fn pci_config_read_word(bus: u8, slot: u8, func: u8, offset: u8) -> u16;
    fn pci_config_read_byte(bus: u8, slot: u8, func: u8, offset: u8) -> u8;
    fn pci_config_write_dword(bus: u8, slot: u8, func: u8, offset: u8, data: u32);
    fn pci_config_write_word(bus: u8, slot: u8, func: u8, offset: u8, data: u16);
}

// ---- PCI constants ----
const PCI_STATUS: u8 = 0x06;
const PCI_STATUS_CAP_LIST: u16 = 0x0010;
const PCI_CAP_PTR: u8 = 0x34;

// ---- Capability IDs ----
const PCI_CAP_ID_MSI: u8 = 0x05;

// ---- MSI capability register offsets (relative to capability base) ----
const MSI_CAP_ID: u8 = 0x00;
const MSI_NEXT_PTR: u8 = 0x01;
const MSI_CTRL: u8 = 0x02;
const MSI_ADDR: u8 = 0x04;
const MSI_UPPER_ADDR: u8 = 0x08;
const MSI_DATA_32: u8 = 0x08;
const MSI_DATA_64: u8 = 0x0C;

// ---- Message Control register bits ----
const MSI_CTRL_ENABLE: u16 = 0x0001;
const MSI_CTRL_MME_MASK: u16 = 0x0070;
const MSI_CTRL_64BIT: u16 = 0x0080;

// ---- xAPIC message address base ----
const MSI_ADDR_BASE: u32 = 0xFEE00000;

/// Walk the PCI capabilities list to find the MSI capability.
///
/// Reads exactly one byte for the Capability ID and Next Pointer to avoid
/// alignment issues. Returns the capability offset, or `None` if MSI is
/// unsupported by the device.
fn find_msi_cap(bus: u8, slot: u8, func: u8) -> Option<u8> {
    let status = unsafe { pci_config_read_word(bus, slot, func, PCI_STATUS) };
    if status & PCI_STATUS_CAP_LIST == 0 {
        return None;
    }

    let mut offset = unsafe { pci_config_read_byte(bus, slot, func, PCI_CAP_PTR) } & 0xFC;
    if offset == 0 {
        return None;
    }

    loop {
        let cap_id = unsafe { pci_config_read_byte(bus, slot, func, offset + MSI_CAP_ID) };
        if cap_id == PCI_CAP_ID_MSI {
            return Some(offset);
        }
        let next = unsafe { pci_config_read_byte(bus, slot, func, offset + MSI_NEXT_PTR) };
        if next == 0 {
            return None;
        }
        offset = next & 0xFC;
    }
}

/// Enable MSI on a PCI device.
///
/// # Arguments
/// - `bus`: PCI bus number
/// - `slot`: PCI device/slot number
/// - `func`: PCI function number
/// - `vector`: The interrupt vector to use (must have a valid IDT entry)
/// - `apic_id`: The target Local APIC ID
///
/// # Returns
/// - `0` on success
/// - `-1` if the device does not support MSI or the capability is not found
#[no_mangle]
pub extern "C" fn rs_msi_enable(
    bus: u8,
    slot: u8,
    func: u8,
    vector: u8,
    apic_id: u8,
) -> i32 {
    let cap = match find_msi_cap(bus, slot, func) {
        Some(c) => c,
        None => return -1,
    };

    // Read Message Control to determine addressing mode
    let mc = unsafe { pci_config_read_word(bus, slot, func, cap + MSI_CTRL) };

    // Construct message address (xAPIC physical destination mode)
    let message_addr = MSI_ADDR_BASE | ((apic_id as u32) << 12);

    // Message data: Fixed delivery mode, edge-triggered, physical destination
    let message_data = vector as u16;

    // Program the Message Address register
    unsafe {
        pci_config_write_dword(bus, slot, func, cap + MSI_ADDR, message_addr);
    }

    if mc & MSI_CTRL_64BIT != 0 {
        // 64-bit capable device: zero out the Upper Address, write data at +0x0C
        unsafe {
            pci_config_write_dword(bus, slot, func, cap + MSI_UPPER_ADDR, 0);
            pci_config_write_word(bus, slot, func, cap + MSI_DATA_64, message_data);
        }
    } else {
        // 32-bit capable device: write data at +0x08
        unsafe {
            pci_config_write_word(bus, slot, func, cap + MSI_DATA_32, message_data);
        }
    }

    // Read-modify-write the Message Control register:
    // - Set bit 0 to enable MSI
    // - Clear bits 6:4 (MME) to advertise only 1 vector
    let mc_new = (mc & !MSI_CTRL_MME_MASK) | MSI_CTRL_ENABLE;
    unsafe {
        pci_config_write_word(bus, slot, func, cap + MSI_CTRL, mc_new);
    }

    0
}
