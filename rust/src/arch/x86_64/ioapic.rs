use core::cell::UnsafeCell;
use core::hint::spin_loop;
use core::ptr::{read_volatile, write_volatile};
use core::sync::atomic::{AtomicBool, Ordering};

// ---- IO-APIC register indices ----
const IOREGSEL: usize = 0x00;
const IOWIN: usize = 0x10;
const IOAPICVER: u8 = 0x01;
const RTE_BASE: u8 = 0x10;

// ---- RTE bit-field constants (64-bit layout) ----
const RTE_VECTOR_MASK: u64 = 0x0000_0000_0000_00FF;
const RTE_DELIVERY_MODE_SHIFT: u64 = 8;
const RTE_DELIVERY_MODE_MASK: u64 = 0x0000_0000_0000_0700;
const RTE_DEST_MODE_SHIFT: u64 = 11;
const RTE_DEST_MODE_MASK: u64 = 0x0000_0000_0000_0800;
const RTE_POLARITY_SHIFT: u64 = 13;
const RTE_TRIGGER_SHIFT: u64 = 15;
const RTE_MASK_MASK: u64 = 0x0000_0000_0001_0000;
const RTE_DEST_SHIFT: u64 = 56;

// ---- Spinlock (SMP-safe) ----
struct Spinlock {
    locked: AtomicBool,
}

impl Spinlock {
    const fn new() -> Self {
        Spinlock {
            locked: AtomicBool::new(false),
        }
    }

    fn lock(&self) {
        while self.locked.swap(true, Ordering::Acquire) {
            while self.locked.load(Ordering::Relaxed) {
                spin_loop();
            }
        }
    }

    fn unlock(&self) {
        self.locked.store(false, Ordering::Release);
    }
}

// ---- Core IO-APIC driver ----
struct IoApic {
    base: *mut u32,
    max_intr: u8,
}

impl IoApic {
    fn new(base: *mut u32) -> Self {
        let mut ioapic = IoApic {
            base,
            max_intr: 0,
        };
        ioapic.max_intr = ioapic.read_max_intr();
        ioapic.mask_all();
        ioapic
    }

    unsafe fn write_reg(&self, reg: u8, data: u32) {
        write_volatile(self.base.add(IOREGSEL / 4), reg as u32);
        write_volatile(self.base.add(IOWIN / 4), data);
    }

    unsafe fn read_reg(&self, reg: u8) -> u32 {
        write_volatile(self.base.add(IOREGSEL / 4), reg as u32);
        read_volatile(self.base.add(IOWIN / 4))
    }

    fn read_max_intr(&self) -> u8 {
        let ver = unsafe { self.read_reg(IOAPICVER) };
        ((ver >> 16) & 0xFF) as u8
    }

    unsafe fn read_rte(&self, gsi: u8) -> u64 {
        let low = self.read_reg(RTE_BASE + 2 * gsi);
        let high = self.read_reg(RTE_BASE + 2 * gsi + 1);
        (low as u64) | ((high as u64) << 32)
    }

    unsafe fn write_rte(&self, gsi: u8, value: u64) {
        let low = value as u32;
        let high = (value >> 32) as u32;
        self.write_reg(RTE_BASE + 2 * gsi, low);
        self.write_reg(RTE_BASE + 2 * gsi + 1, high);
    }

    fn mask_all(&self) {
        for gsi in 0..=self.max_intr {
            unsafe {
                let mut rte = self.read_rte(gsi);
                rte |= RTE_MASK_MASK;
                self.write_rte(gsi, rte);
            }
        }
    }

    fn set_mask(&self, gsi: u8, mask: bool) {
        if gsi > self.max_intr {
            return;
        }
        unsafe {
            let mut rte = self.read_rte(gsi);
            if mask {
                rte |= RTE_MASK_MASK;
            } else {
                rte &= !RTE_MASK_MASK;
            }
            self.write_rte(gsi, rte);
        }
    }

    fn route(&self, gsi: u8, vector: u8, apic_id: u8, active_low: bool, level_triggered: bool) {
        if gsi > self.max_intr {
            return;
        }
        let mut rte: u64 = 0;
        rte |= (vector as u64) & RTE_VECTOR_MASK;
        rte |= (0u64 << RTE_DELIVERY_MODE_SHIFT) & RTE_DELIVERY_MODE_MASK;
        rte |= (0u64 << RTE_DEST_MODE_SHIFT) & RTE_DEST_MODE_MASK;
        if active_low {
            rte |= 1 << RTE_POLARITY_SHIFT;
        }
        if level_triggered {
            rte |= 1 << RTE_TRIGGER_SHIFT;
        }
        rte |= RTE_MASK_MASK;
        rte |= (apic_id as u64) << RTE_DEST_SHIFT;
        unsafe {
            self.write_rte(gsi, rte);
        }
    }
}

// ---- Synchronised global state (protected by spinlock) ----
struct LockedIoApic {
    lock: Spinlock,
    data: UnsafeCell<Option<IoApic>>,
}

unsafe impl Sync for LockedIoApic {}

impl LockedIoApic {
    const fn new() -> Self {
        LockedIoApic {
            lock: Spinlock::new(),
            data: UnsafeCell::new(None),
        }
    }

    fn init(&self, base: usize) -> i32 {
        self.lock.lock();
        let result = unsafe {
            let cell = &mut *self.data.get();
            *cell = Some(IoApic::new(base as *mut u32));
            0i32
        };
        self.lock.unlock();
        result
    }

    fn with<F, T>(&self, f: F) -> T
    where
        F: FnOnce(&IoApic) -> T,
    {
        self.lock.lock();
        let result = unsafe {
            let cell = &*self.data.get();
            match cell.as_ref() {
                Some(ioapic) => f(ioapic),
                None => panic!("IOAPIC not initialized"),
            }
        };
        self.lock.unlock();
        result
    }
}

static IOAPIC: LockedIoApic = LockedIoApic::new();

// ---- C-callable FFI exports ----

#[no_mangle]
pub extern "C" fn rs_ioapic_init(base_virt_addr: usize) -> i32 {
    IOAPIC.init(base_virt_addr)
}

#[no_mangle]
pub extern "C" fn rs_ioapic_route(
    gsi: u8,
    vector: u8,
    apic_id: u8,
    active_low: bool,
    level_triggered: bool,
) -> i32 {
    IOAPIC.with(|ioapic| {
        if gsi > ioapic.max_intr {
            return -1;
        }
        ioapic.route(gsi, vector, apic_id, active_low, level_triggered);
        0
    })
}

#[no_mangle]
pub extern "C" fn rs_ioapic_set_mask(gsi: u8, mask: bool) -> i32 {
    IOAPIC.with(|ioapic| {
        if gsi > ioapic.max_intr {
            return -1;
        }
        ioapic.set_mask(gsi, mask);
        0
    })
}
