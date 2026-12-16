// isr.c - Full Implementation with Debug
#include "isr.h"
#include "../../drivers/ports.h"
#include "../../drivers/vga.h"
#include "../string.h"
#include "../crash.h"
#include "idt.h"

isr_t interrupt_handlers[256];
volatile uint64_t spurious_apic_count = 0;
volatile uint64_t spurious_pic_count = 0;

extern void isr0();
extern void isr1();
extern void isr2();
extern void isr3();
extern void isr4();
extern void isr5();
extern void isr6();
extern void isr7();
extern void isr8();
extern void isr9();
extern void isr10();
extern void isr11();
extern void isr12();
extern void isr13();
extern void isr14();
extern void isr15();
extern void isr16();
extern void isr17();
extern void isr18();
extern void isr19();
extern void isr20();
extern void isr21();
extern void isr22();
extern void isr23();
extern void isr24();
extern void isr25();
extern void isr26();
extern void isr27();
extern void isr28();
extern void isr29();
extern void isr30();
extern void isr31();

extern void irq0();
extern void irq1();
extern void irq2();
extern void irq3();
extern void irq4();
extern void irq5();
extern void irq6();
extern void irq7();
extern void irq8();
extern void irq9();
extern void irq10();
extern void irq11();
extern void irq12();
extern void irq13();
extern void irq14();
extern void irq15();

void isr_install() {
  for (int i = 0; i < 256; i++) {
    interrupt_handlers[i] = 0;
  }

  // Exceptions (IST=1 for NMI [2], Double Fault [8], Machine Check [18]; DPL=3 for #BP [3])
  idt_set_gate(0, (uint64_t)isr0, 0x08, 0x8E);
  idt_set_gate(1, (uint64_t)isr1, 0x08, 0x8E);
  idt_set_gate_ist(2, (uint64_t)isr2, 0x08, 0x8E, 1);
  idt_set_gate(3, (uint64_t)isr3, 0x08, 0xEE);
  idt_set_gate(4, (uint64_t)isr4, 0x08, 0x8E);
  idt_set_gate(5, (uint64_t)isr5, 0x08, 0x8E);
  idt_set_gate(6, (uint64_t)isr6, 0x08, 0x8E);
  idt_set_gate(7, (uint64_t)isr7, 0x08, 0x8E);
  idt_set_gate_ist(8, (uint64_t)isr8, 0x08, 0x8E, 1);
  idt_set_gate(9, (uint64_t)isr9, 0x08, 0x8E);
  idt_set_gate(10, (uint64_t)isr10, 0x08, 0x8E);
  idt_set_gate(11, (uint64_t)isr11, 0x08, 0x8E);
  idt_set_gate(12, (uint64_t)isr12, 0x08, 0x8E);
  idt_set_gate(13, (uint64_t)isr13, 0x08, 0x8E);
  idt_set_gate(14, (uint64_t)isr14, 0x08, 0x8E);
  idt_set_gate(15, (uint64_t)isr15, 0x08, 0x8E);
  idt_set_gate(16, (uint64_t)isr16, 0x08, 0x8E);
  idt_set_gate(17, (uint64_t)isr17, 0x08, 0x8E);
  idt_set_gate_ist(18, (uint64_t)isr18, 0x08, 0x8E, 1);
  idt_set_gate(19, (uint64_t)isr19, 0x08, 0x8E);
  idt_set_gate(20, (uint64_t)isr20, 0x08, 0x8E);
  idt_set_gate(21, (uint64_t)isr21, 0x08, 0x8E);
  idt_set_gate(22, (uint64_t)isr22, 0x08, 0x8E);
  idt_set_gate(23, (uint64_t)isr23, 0x08, 0x8E);
  idt_set_gate(24, (uint64_t)isr24, 0x08, 0x8E);
  idt_set_gate(25, (uint64_t)isr25, 0x08, 0x8E);
  idt_set_gate(26, (uint64_t)isr26, 0x08, 0x8E);
  idt_set_gate(27, (uint64_t)isr27, 0x08, 0x8E);
  idt_set_gate(28, (uint64_t)isr28, 0x08, 0x8E);
  idt_set_gate(29, (uint64_t)isr29, 0x08, 0x8E);
  idt_set_gate(30, (uint64_t)isr30, 0x08, 0x8E);
  idt_set_gate(31, (uint64_t)isr31, 0x08, 0x8E);

  // IRQs
  idt_set_gate(32, (uint64_t)irq0, 0x08, 0x8E);
  idt_set_gate(33, (uint64_t)irq1, 0x08, 0x8E);
  idt_set_gate(34, (uint64_t)irq2, 0x08, 0x8E);
  idt_set_gate(35, (uint64_t)irq3, 0x08, 0x8E);
  idt_set_gate(36, (uint64_t)irq4, 0x08, 0x8E);
  idt_set_gate(37, (uint64_t)irq5, 0x08, 0x8E);
  idt_set_gate(38, (uint64_t)irq6, 0x08, 0x8E);
  idt_set_gate(39, (uint64_t)irq7, 0x08, 0x8E);
  idt_set_gate(40, (uint64_t)irq8, 0x08, 0x8E);
  idt_set_gate(41, (uint64_t)irq9, 0x08, 0x8E);
  idt_set_gate(42, (uint64_t)irq10, 0x08, 0x8E);
  idt_set_gate(43, (uint64_t)irq11, 0x08, 0x8E);
  idt_set_gate(44, (uint64_t)irq12, 0x08, 0x8E);
  idt_set_gate(45, (uint64_t)irq13, 0x08, 0x8E);
  idt_set_gate(46, (uint64_t)irq14, 0x08, 0x8E);
  idt_set_gate(47, (uint64_t)irq15, 0x08, 0x8E);

  // LAPIC timer (SMP scheduling)
  extern void isr48();
  idt_set_gate(48, (uint64_t)isr48, 0x08, 0x8E);

  // Software Yield (SMP scheduling)
  extern void isr49();
  idt_set_gate(49, (uint64_t)isr49, 0x08, 0x8E);

  // Cross-Core TLB Shootdown IPI (Vector 0xFD = 253)
  extern void isr253();
  idt_set_gate(253, (uint64_t)isr253, 0x08, 0x8E);

  // Spurious APIC Vector (Vector 0xFF = 255, no EOI)
  extern void isr255();
  idt_set_gate(255, (uint64_t)isr255, 0x08, 0x8E);

  // Syscall (int 0x80, DPL 3) - use SMAP-aware stub
  extern void isr128_smap();
  idt_set_gate(128, (uint64_t)isr128_smap, 0x08, 0xEE);
}

#include "paging.h"

static int isr_va_is_mapped(uint64_t va) {
  if (va < 0x1000ULL)
    return 0;
  if (va >= 0x0000800000000000ULL && va < 0xFFFF800000000000ULL)
    return 0;

  uint64_t cr3 = 0;
  __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
  uint64_t *pml4 = (uint64_t *)page_table_virt(cr3 & ~0xFFFULL);
  uint64_t pml4e = pml4[(va >> 39) & 0x1FF];
  if (!(pml4e & 1))
    return 0;

  uint64_t *pdpt = (uint64_t *)page_table_virt(pml4e & 0x000FFFFFFFFFF000ULL);
  uint64_t pdpte = pdpt[(va >> 30) & 0x1FF];
  if (!(pdpte & 1))
    return 0;
  if (pdpte & 0x80)
    return 1; // 1GB huge page

  uint64_t *pd = (uint64_t *)page_table_virt(pdpte & 0x000FFFFFFFFFF000ULL);
  uint64_t pde = pd[(va >> 21) & 0x1FF];
  if (!(pde & 1))
    return 0;
  if (pde & 0x80)
    return 1; // 2MB huge page

  uint64_t *pt = (uint64_t *)page_table_virt(pde & 0x000FFFFFFFFFF000ULL);
  uint64_t pte = pt[(va >> 12) & 0x1FF];
  return (pte & 1) ? 1 : 0;
}

static void isr_print_hex_byte(uint8_t b) {
  static const char hex[] = "0123456789abcdef";
  char out[3];
  out[0] = hex[(b >> 4) & 0x0F];
  out[1] = hex[b & 0x0F];
  out[2] = '\0';
  print_serial(out);
}

uint64_t isr_handler(registers_t *regs) {
  if (regs->int_no < 32) {
    if (regs->int_no == 14) {
      uint64_t r = page_fault_handler(regs);
      if (r)
        return r;
      print_serial("PAGE FAULT DETECTED!\n");
    }

    print_serial("EXCEPTION: ");
    char n_str[32];
    print_serial("Int:");
    k_itoa(regs->int_no, n_str);
    print_serial(n_str);
    print_serial(" RIP: 0x");
    k_itoa_hex(regs->rip, n_str);
    print_serial(n_str);
    print_serial(" ERR: 0x");
    k_itoa_hex(regs->err_code, n_str);
    print_serial(n_str);
    print_serial("\n");
    
    if (regs->int_no == 14) {
      uint64_t cr2;
      __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
      print_serial(" CR2: 0x");
      k_itoa_hex(cr2 >> 32, n_str);
      print_serial(n_str);
      print_serial("_");
      k_itoa_hex((uint32_t)cr2, n_str);
      print_serial(n_str);
      print_serial("\n");
    }

    print_serial(" RSP: 0x");
    k_itoa_hex(regs->rsp, n_str);
    print_serial(n_str);
    print_serial(" CS: 0x");
    k_itoa_hex(regs->cs, n_str);
    print_serial(n_str);
    print_serial(" SS: 0x");
    k_itoa_hex(regs->ss, n_str);
    print_serial(n_str);
    print_serial("\n");

    // Fault-safe hex dump of instruction bytes at RIP
    print_serial(" Code: ");
    if (isr_va_is_mapped(regs->rip) && isr_va_is_mapped(regs->rip + 7)) {
      uint8_t *code = (uint8_t *)regs->rip;
      for (int i = 0; i < 8; i++) {
        isr_print_hex_byte(code[i]);
        print_serial(" ");
      }
    } else {
      print_serial("<unmapped RIP>");
    }
    print_serial("\n");

    // Dump key registers for debugging
    print_serial(" RDI: 0x");
    k_itoa_hex(regs->rdi, n_str);
    print_serial(n_str);
    print_serial(" R8: 0x");
    k_itoa_hex(regs->r8, n_str);
    print_serial(n_str);
    print_serial("\n");
    print_serial(" RDX: 0x");
    k_itoa_hex(regs->rdx, n_str);
    print_serial(n_str);
    print_serial(" RSI: 0x");
    k_itoa_hex(regs->rsi, n_str);
    print_serial(n_str);
    print_serial("\n");
    print_serial(" RCX: 0x");
    k_itoa_hex(regs->rcx, n_str);
    print_serial(n_str);
    print_serial(" RAX: 0x");
    k_itoa_hex(regs->rax, n_str);
    print_serial(n_str);
    print_serial("\n");

    // Try to recover (kill the offending app) or panic on a real kernel bug.
    return crash_handle_fault(regs);
  }

  if (interrupt_handlers[regs->int_no] != 0) {
    isr_t handler = interrupt_handlers[regs->int_no];
    uint64_t ret = handler(regs);
    return (ret != 0) ? ret : (uint64_t)regs;
  }

  return (uint64_t)regs;
}

uint64_t irq_handler(registers_t *regs) {
  uint64_t ret_esp = (uint64_t)regs;
  if (interrupt_handlers[regs->int_no] != 0) {
    isr_t handler = interrupt_handlers[regs->int_no];
    uint64_t ret = handler(regs);
    if (ret != 0) ret_esp = ret;
  }

  // Send EOI
  extern uint32_t local_apic_phys_addr;
  extern uint32_t io_apic_phys_addr;
  if (local_apic_phys_addr && io_apic_phys_addr) {
    extern void lapic_eoi(void);
    lapic_eoi();
  } else {
    // Legacy 8259 PIC EOI with spurious IRQ7 / IRQ15 suppression (OCW3 = 0x0B reads ISR)
    if (regs->int_no == 39) {
      outb(0x20, 0x0B);
      if (!(inb(0x20) & 0x80)) {
        spurious_pic_count++;
        return ret_esp; // Spurious IRQ7: do not send EOI
      }
    } else if (regs->int_no == 47) {
      outb(0xA0, 0x0B);
      if (!(inb(0xA0) & 0x80)) {
        spurious_pic_count++;
        outb(0x20, 0x20); // Spurious IRQ15: EOI Master only
        return ret_esp;
      }
    }
    if (regs->int_no >= 40) {
      outb(0xA0, 0x20); // Slave
    }
    outb(0x20, 0x20); // Master
  }

  return ret_esp;
}

void register_interrupt_handler(uint8_t n, isr_t handler) {
  interrupt_handlers[n] = handler;
}
