// USB HID 1.11 Report Descriptor Parser for 3rd-party mice & wireless dongles.
// Imitates Linux drivers/hid/hid-core.c (hid_parse_report) for Generic Desktop
// Mouse (Usage Page 0x01, Usages X=0x30, Y=0x31, Wheel=0x38) and Buttons (0x09).

pub const MAX_MOUSE_LAYOUTS: usize = 8;

#[derive(Copy, Clone)]
pub struct MouseField {
    pub bit_off: u16,
    pub bits: u8,
    pub is_signed: bool,
    pub present: bool,
}

impl MouseField {
    pub const fn empty() -> Self {
        Self { bit_off: 0, bits: 0, is_signed: false, present: false }
    }
}

#[derive(Copy, Clone)]
pub struct MouseReportLayout {
    pub active: bool,
    pub report_id: u8, // 0 if descriptor has no Report IDs
    pub total_bits: u16,
    pub buttons: MouseField,
    pub x: MouseField,
    pub y: MouseField,
    pub wheel: MouseField,
}

impl MouseReportLayout {
    pub const fn empty() -> Self {
        Self {
            active: false,
            report_id: 0,
            total_bits: 0,
            buttons: MouseField::empty(),
            x: MouseField::empty(),
            y: MouseField::empty(),
            wheel: MouseField::empty(),
        }
    }
}

#[derive(Copy, Clone)]
pub struct HidMouseProfile {
    pub valid: bool,
    pub uses_report_ids: bool,
    pub layouts: [MouseReportLayout; MAX_MOUSE_LAYOUTS],
}

impl HidMouseProfile {
    pub const fn empty() -> Self {
        Self {
            valid: false,
            uses_report_ids: false,
            layouts: [MouseReportLayout::empty(); MAX_MOUSE_LAYOUTS],
        }
    }
}

#[derive(Copy, Clone)]
struct GlobalState {
    usage_page: u16,
    logical_min: i32,
    logical_max: i32,
    report_size: u16,
    report_count: u16,
    report_id: u8,
}

impl GlobalState {
    const fn new() -> Self {
        Self {
            usage_page: 0,
            logical_min: 0,
            logical_max: 0,
            report_size: 0,
            report_count: 0,
            report_id: 0,
        }
    }
}

fn read_item_u32(data: &[u8]) -> u32 {
    let mut v = 0u32;
    for (i, &b) in data.iter().take(4).enumerate() {
        v |= (b as u32) << (i * 8);
    }
    v
}

fn read_item_i32(data: &[u8]) -> i32 {
    match data.len() {
        0 => 0,
        1 => data[0] as i8 as i32,
        2 => i16::from_le_bytes([data[0], data[1]]) as i32,
        _ => i32::from_le_bytes([
            data[0],
            data[1],
            *data.get(2).unwrap_or(&0),
            *data.get(3).unwrap_or(&0),
        ]),
    }
}

fn find_or_alloc_layout(profile: &mut HidMouseProfile, report_id: u8) -> Option<usize> {
    for i in 0..MAX_MOUSE_LAYOUTS {
        if profile.layouts[i].active && profile.layouts[i].report_id == report_id {
            return Some(i);
        }
    }
    for i in 0..MAX_MOUSE_LAYOUTS {
        if !profile.layouts[i].active {
            profile.layouts[i] = MouseReportLayout::empty();
            profile.layouts[i].active = true;
            profile.layouts[i].report_id = report_id;
            return Some(i);
        }
    }
    None
}

pub fn parse_mouse_report_descriptor(desc: &[u8]) -> HidMouseProfile {
    let mut profile = HidMouseProfile::empty();
    let mut g = GlobalState::new();
    let mut g_stack = [GlobalState::new(); 4];
    let mut g_sp: usize = 0;

    let mut local_usages = [0u16; 32];
    let mut local_usage_len: usize = 0;
    let mut usage_min: u16 = 0;
    let mut usage_max: u16 = 0;
    let mut has_usage_range = false;

    let mut in_mouse_collection = false;
    let mut col_depth: usize = 0;
    let mut mouse_col_depth: usize = 0;

    let mut idx = 0usize;
    while idx < desc.len() {
        let prefix = desc[idx];
        idx += 1;

        // Long item (0xFE)
        if prefix == 0xFE {
            if idx + 1 >= desc.len() { break; }
            let dlen = desc[idx] as usize;
            idx = idx.saturating_add(2 + dlen);
            continue;
        }

        let size_code = prefix & 0x03;
        let dlen: usize = match size_code {
            0 => 0,
            1 => 1,
            2 => 2,
            _ => 4,
        };
        if idx + dlen > desc.len() { break; }
        let data = &desc[idx..idx + dlen];
        idx += dlen;

        let item_type = (prefix >> 2) & 0x03;
        let tag = (prefix >> 4) & 0x0F;

        match item_type {
            // Main items
            0 => {
                match tag {
                    // Collection (0xA0)
                    0x0A => {
                        col_depth += 1;
                        let col_usage = if local_usage_len > 0 { local_usages[0] } else { 0 };
                        if g.usage_page == 0x01 && (col_usage == 0x02 || col_usage == 0x01) {
                            if !in_mouse_collection {
                                in_mouse_collection = true;
                                mouse_col_depth = col_depth;
                            }
                        }
                    }
                    // End Collection (0xC0)
                    0x0C => {
                        if in_mouse_collection && col_depth == mouse_col_depth {
                            in_mouse_collection = false;
                        }
                        if col_depth > 0 { col_depth -= 1; }
                    }
                    // Input (0x80)
                    0x08 => {
                        let flags = read_item_u32(data);
                        let is_const = (flags & 0x01) != 0;
                        let is_rel = (flags & 0x04) != 0;
                        let sz = g.report_size;
                        let cnt = g.report_count;
                        if let Some(li) = find_or_alloc_layout(&mut profile, g.report_id) {
                            let base_off = profile.layouts[li].total_bits;
                            if !is_const && sz > 0 && sz <= 32 && cnt > 0 && in_mouse_collection {
                                if g.usage_page == 0x09 {
                                    // Button page: pack contiguous buttons into one field
                                    if !profile.layouts[li].buttons.present {
                                        let total_btn_bits = (sz * cnt).min(16) as u8;
                                        profile.layouts[li].buttons = MouseField {
                                            bit_off: base_off,
                                            bits: total_btn_bits,
                                            is_signed: false,
                                            present: true,
                                        };
                                    }
                                } else if g.usage_page == 0x01 && is_rel {
                                    for c in 0..(cnt as usize) {
                                        let u = if c < local_usage_len {
                                            local_usages[c]
                                        } else if has_usage_range {
                                            usage_min.saturating_add(c as u16).min(usage_max)
                                        } else if local_usage_len > 0 {
                                            local_usages[local_usage_len - 1]
                                        } else {
                                            0
                                        };
                                        let field = MouseField {
                                            bit_off: base_off.saturating_add((c as u16) * sz),
                                            bits: sz as u8,
                                            is_signed: g.logical_min < 0,
                                            present: true,
                                        };
                                        match u {
                                            0x30 => profile.layouts[li].x = field,
                                            0x31 => profile.layouts[li].y = field,
                                            0x38 => profile.layouts[li].wheel = field,
                                            _ => {}
                                        }
                                    }
                                }
                            }
                            profile.layouts[li].total_bits =
                                base_off.saturating_add(sz.saturating_mul(cnt));
                        }
                    }
                    _ => {}
                }
                // Main items always reset Local state
                local_usage_len = 0;
                usage_min = 0;
                usage_max = 0;
                has_usage_range = false;
            }
            // Global items
            1 => match tag {
                0x00 => g.usage_page = read_item_u32(data) as u16,
                0x01 => g.logical_min = read_item_i32(data),
                0x02 => g.logical_max = read_item_i32(data),
                0x07 => g.report_size = read_item_u32(data) as u16,
                0x08 => {
                    g.report_id = read_item_u32(data) as u8;
                    if g.report_id != 0 {
                        profile.uses_report_ids = true;
                    }
                }
                0x09 => g.report_count = read_item_u32(data) as u16,
                0x0A => {
                    if g_sp < g_stack.len() {
                        g_stack[g_sp] = g;
                        g_sp += 1;
                    }
                }
                0x0B => {
                    if g_sp > 0 {
                        g_sp -= 1;
                        g = g_stack[g_sp];
                    }
                }
                _ => {}
            },
            // Local items
            2 => match tag {
                0x00 => {
                    if local_usage_len < local_usages.len() {
                        local_usages[local_usage_len] = read_item_u32(data) as u16;
                        local_usage_len += 1;
                    }
                }
                0x01 => {
                    usage_min = read_item_u32(data) as u16;
                    has_usage_range = true;
                }
                0x02 => {
                    usage_max = read_item_u32(data) as u16;
                    has_usage_range = true;
                }
                _ => {}
            },
            _ => {}
        }
    }

    for i in 0..MAX_MOUSE_LAYOUTS {
        let l = &profile.layouts[i];
        if l.active && l.x.present && l.y.present {
            profile.valid = true;
            break;
        }
    }
    profile
}

fn extract_field_value(payload: &[u8], f: MouseField) -> i32 {
    if !f.present || f.bits == 0 || f.bits > 32 {
        return 0;
    }
    let mut raw: u32 = 0;
    for b in 0..(f.bits as usize) {
        let bit_idx = (f.bit_off as usize) + b;
        let byte_idx = bit_idx >> 3;
        let bit_in_byte = bit_idx & 7;
        if byte_idx < payload.len() {
            let bit = ((payload[byte_idx] >> bit_in_byte) & 1) as u32;
            raw |= bit << b;
        }
    }
    if f.is_signed && f.bits < 32 {
        let sign_bit = 1u32 << (f.bits - 1);
        if (raw & sign_bit) != 0 {
            let mask = !((1u32 << f.bits) - 1);
            return (raw | mask) as i32;
        }
    }
    raw as i32
}

pub fn decode_mouse_packet(profile: &HidMouseProfile, pkt: &[u8]) -> Option<(i32, i32, i32, i32)> {
    if !profile.valid || pkt.is_empty() {
        return None;
    }
    let (rid, payload) = if profile.uses_report_ids {
        (pkt[0], &pkt[1..])
    } else {
        (0u8, pkt)
    };

    for i in 0..MAX_MOUSE_LAYOUTS {
        let l = &profile.layouts[i];
        if l.active && l.report_id == rid && l.x.present && l.y.present {
            let btns = if l.buttons.present {
                (extract_field_value(payload, l.buttons) as u32 & 0x07) as i32
            } else {
                0
            };
            let dx = extract_field_value(payload, l.x);
            let dy = extract_field_value(payload, l.y);
            let wheel = if l.wheel.present {
                extract_field_value(payload, l.wheel)
            } else {
                0
            };
            return Some((dx, dy, btns, wheel));
        }
    }
    None
}
