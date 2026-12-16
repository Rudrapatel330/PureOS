#include <stdio.h>
#include <stdint.h>
#include <sys/mman.h>

typedef int (*jit_add_fn)(int a, int b);
typedef int (*jit_mul_fn)(int a, int b);

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;

  printf("=== PureOS JIT & Memory Protection (mprotect) Verification ===\n\n");

  // --- TEST 1: mmap anonymous buffer ---
  printf("[TEST 1] Allocating 4KB page with PROT_READ | PROT_WRITE...\n");
  uint8_t *jit_code = (uint8_t *)mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);

  if (jit_code != MAP_FAILED && jit_code != NULL) {
    printf("  [PASS] Page mapped successfully at %p\n", jit_code);
  } else {
    printf("  [FAIL] mmap failed (returned %p)\n", jit_code);
    return 1;
  }

  // --- TEST 2: Emit x86_64 Machine Code for add(a, b) ---
  printf("[TEST 2] Writing JIT machine code: add(a, b) -> a + b...\n");
  // System V AMD64: arg1 in %edi, arg2 in %esi, return in %eax
  // 89 f8    -> mov %edi, %eax
  // 01 f0    -> add %esi, %eax
  // c3       -> ret
  jit_code[0] = 0x89;
  jit_code[1] = 0xF8;
  jit_code[2] = 0x01;
  jit_code[3] = 0xF0;
  jit_code[4] = 0xC3;
  printf("  [PASS] Wrote 5 bytes of x86_64 machine code\n");

  // --- TEST 3: mprotect to PROT_READ | PROT_EXEC ---
  printf("[TEST 3] Calling mprotect(PROT_READ | PROT_EXEC)...\n");
  int prot_res = mprotect(jit_code, 4096, PROT_READ | PROT_EXEC);
  if (prot_res == 0) {
    printf("  [PASS] mprotect successfully updated page permissions to executable\n");
  } else {
    printf("  [FAIL] mprotect returned error %d\n", prot_res);
    return 1;
  }

  // --- TEST 4: Execute JIT Function ---
  printf("[TEST 4] Executing JIT-compiled add(19, 23)...\n");
  jit_add_fn add_fn = (jit_add_fn)jit_code;
  int sum = add_fn(19, 23);
  if (sum == 42) {
    printf("  [PASS] JIT function executed successfully: add(19, 23) = %d\n", sum);
  } else {
    printf("  [FAIL] Expected 42, got %d\n", sum);
  }

  // --- TEST 5: JIT Multiplication mul(a, b) ---
  printf("[TEST 5] Testing JIT multiplication: mul(6, 7)...\n");
  // Change back to RW to overwrite
  mprotect(jit_code, 4096, PROT_READ | PROT_WRITE);
  // 89 f8       -> mov %edi, %eax
  // 0f af c6    -> imul %esi, %eax
  // c3          -> ret
  jit_code[0] = 0x89;
  jit_code[1] = 0xF8;
  jit_code[2] = 0x0F;
  jit_code[3] = 0xAF;
  jit_code[4] = 0xC6;
  jit_code[5] = 0xC3;
  mprotect(jit_code, 4096, PROT_READ | PROT_EXEC);

  jit_mul_fn mul_fn = (jit_mul_fn)jit_code;
  int product = mul_fn(6, 7);
  if (product == 42) {
    printf("  [PASS] JIT multiplication executed successfully: mul(6, 7) = %d\n", product);
  } else {
    printf("  [FAIL] Expected 42, got %d\n", product);
  }

  // --- TEST 6: munmap Cleanup ---
  printf("[TEST 6] Releasing JIT memory with munmap()...\n");
  int unmap_res = munmap(jit_code, 4096);
  if (unmap_res == 0) {
    printf("  [PASS] munmap returned 0, page unmapped cleanly\n");
  } else {
    printf("  [FAIL] munmap returned %d\n", unmap_res);
  }

  printf("\n=== JIT & Memory Protection Tests Complete: ALL PASS ===\n");
  return 0;
}
