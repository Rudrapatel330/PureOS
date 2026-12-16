#include "../../lib/libpure.h"
#include <stdio.h>

int main() {
  printf("=== PureOS Process & IPC Verification ===\n");

  // --- Part 1: fork & waitpid ---
  printf("[TEST 1] Testing fork and waitpid...\n");
  int pid = pure_fork();
  if (pid == 0) {
    pure_exit(42);
  }

  int st = 0;
  int r = pure_waitpid(pid, &st, 0);
  if (r == pid && WEXITSTATUS(st) == 42) {
    printf("  [PASS] waitpid reaped child %d with status %d\n", r, WEXITSTATUS(st));
  } else {
    printf("  [FAIL] waitpid returned %d, status %d\n", r, WEXITSTATUS(st));
  }

  int r_nohang = pure_waitpid(-1, &st, WNOHANG);
  if (r_nohang == -1) {
    printf("  [PASS] WNOHANG returned -1 for non-existent child\n");
  } else {
    printf("  [FAIL] WNOHANG returned %d\n", r_nohang);
  }

  // --- Part 2: second waitpid on already-reaped child ---
  printf("[TEST 2] Testing second waitpid on reaped child...\n");
  int r_again = pure_waitpid(pid, &st, 0);
  if (r_again == -1) {
    printf("  [PASS] Second waitpid returned -1 (already reaped)\n");
  } else {
    printf("  [FAIL] Second waitpid returned %d\n", r_again);
  }

  // --- Part 3: Fork memory separation ---
  printf("[TEST 3] Testing fork memory isolation...\n");
  volatile int shared_var = 100;
  int mem_pid = pure_fork();
  if (mem_pid == 0) {
    shared_var = 999;
    pure_exit(0);
  }
  pure_waitpid(mem_pid, &st, 0);
  if (shared_var == 100) {
    printf("  [PASS] Parent memory unmodified by child write (shared_var=%d)\n", shared_var);
  } else {
    printf("  [FAIL] Child write corrupted parent memory (shared_var=%d)\n", shared_var);
  }

  // --- Part 4: Multiple children with waitpid(-1) ---
  printf("[TEST 4] Testing multiple children and waitpid(-1)...\n");
  int mc1 = pure_fork();
  if (mc1 == 0) {
    pure_exit(11);
  }
  int mc2 = pure_fork();
  if (mc2 == 0) {
    pure_exit(22);
  }

  int st1 = 0, st2 = 0;
  int mr1 = pure_waitpid(-1, &st1, 0);
  int mr2 = pure_waitpid(-1, &st2, 0);
  if ((mr1 == mc1 || mr1 == mc2) && (mr2 == mc1 || mr2 == mc2) && (mr1 != mr2)) {
    int code1 = WEXITSTATUS(st1);
    int code2 = WEXITSTATUS(st2);
    if ((code1 == 11 && code2 == 22) || (code1 == 22 && code2 == 11)) {
      printf("  [PASS] Both children reaped: pid %d (status %d), pid %d (status %d)\n", mr1, code1, mr2, code2);
    } else {
      printf("  [FAIL] Unexpected exit codes: %d, %d\n", code1, code2);
    }
  } else {
    printf("  [FAIL] Multi-child waitpid returned %d, %d\n", mr1, mr2);
  }

  // --- Part 5: pure_execve with argv ---
  printf("[TEST 5] Testing execve with argv...\n");
  int exec_pid = pure_fork();
  if (exec_pid == 0) {
    char *args[] = {"argv_test.exe", "15", 0};
    // Try both paths
    pure_execve("/programs/argv_test.exe", args, 0);
    pure_execve("/argv_test.exe", args, 0);
    pure_execve("argv_test.exe", args, 0);
    pure_exit(99); // Failed to exec
  }

  int exec_st = 0;
  int exec_r = pure_waitpid(exec_pid, &exec_st, 0);
  if (exec_r == exec_pid && WEXITSTATUS(exec_st) == 15) {
    printf("  [PASS] execve propagated argv and returned expected exit status 15\n");
  } else {
    printf("  [FAIL] execve child returned %d, exit status %d (expected 15)\n", exec_r, WEXITSTATUS(exec_st));
  }

  // --- Part 6: Blocking pipe read ---
  printf("[TEST 6] Testing blocking pipe read...\n");
  int p1[2];
  if (pure_pipe(p1) < 0) {
    printf("  [FAIL] pure_pipe failed\n");
    return 1;
  }

  int c1 = pure_fork();
  if (c1 == 0) {
    pure_close(p1[0]); // Close read end in child
    const char *msg = "PIPE_SYNC_OK";
    pure_write(p1[1], msg, 12);
    pure_close(p1[1]);
    pure_exit(0);
  }

  pure_close(p1[1]); // Close write end in parent
  char buf[32] = {0};
  int n = pure_read(p1[0], buf, 12);
  if (n == 12) {
    printf("  [PASS] Read 12 bytes: %s\n", buf);
  } else {
    printf("  [FAIL] Expected 12 bytes, got %d\n", n);
  }

  // Read again should return 0 (EOF)
  int eof = pure_read(p1[0], buf, 10);
  if (eof == 0) {
    printf("  [PASS] EOF detected after write end closed\n");
  } else {
    printf("  [FAIL] Expected 0 (EOF), got %d\n", eof);
  }
  pure_close(p1[0]);
  pure_waitpid(c1, &st, 0);

  // --- Part 7: Blocking pipe write (>PIPE_SIZE = 4096 bytes) ---
  printf("[TEST 7] Testing blocking pipe write (capacity > 4KB)...\n");
  int p2[2];
  if (pure_pipe(p2) < 0) {
    printf("  [FAIL] pure_pipe failed\n");
    return 1;
  }

  int c2 = pure_fork();
  if (c2 == 0) {
    pure_close(p2[0]);
    // Child writes 5000 bytes (>4096 bytes, forces writer sleep)
    uint8_t wbuf[5000];
    for (int i = 0; i < 5000; i++) {
      wbuf[i] = (uint8_t)(i & 0xFF);
    }
    int total_w = 0;
    while (total_w < 5000) {
      int wn = pure_write(p2[1], wbuf + total_w, 5000 - total_w);
      if (wn <= 0) break;
      total_w += wn;
    }
    pure_close(p2[1]);
    pure_exit(total_w == 5000 ? 0 : 1);
  }

  pure_close(p2[1]);
  uint8_t rbuf[5000] = {0};
  int total_r = 0;
  int mismatch = 0;
  while (total_r < 5000) {
    int rn = pure_read(p2[0], rbuf + total_r, 500);
    if (rn <= 0) break;
    for (int i = total_r; i < total_r + rn; i++) {
      if (rbuf[i] != (uint8_t)(i & 0xFF)) {
        mismatch++;
      }
    }
    total_r += rn;
  }
  pure_close(p2[0]);
  pure_waitpid(c2, &st, 0);

  if (total_r == 5000 && mismatch == 0 && WEXITSTATUS(st) == 0) {
    printf("  [PASS] 5000 bytes transferred through 4KB pipe with blocking sleep/wake\n");
  } else {
    printf("  [FAIL] Transferred %d/5000 bytes, mismatch=%d, child_st=%d\n", total_r, mismatch, WEXITSTATUS(st));
  }

  // --- Part 8: Broken pipe ---
  printf("[TEST 8] Testing broken pipe on closed read end...\n");
  int p3[2];
  pure_pipe(p3);
  pure_close(p3[0]); // Close read end
  int bw = pure_write(p3[1], "test", 4);
  if (bw == -1) {
    printf("  [PASS] Write to closed read end returned -1 (broken pipe)\n");
  } else {
    printf("  [FAIL] Expected -1, got %d\n", bw);
  }
  pure_close(p3[1]);

  printf("=== All Tests Completed Successfully ===\n");
  return 0;
}
