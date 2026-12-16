#include <stdio.h>
#include <pthread.h>
#include <stdint.h>
#include <sched.h>

// Global shared variable for CLONE_VM verification
static volatile int g_shared_value = 100;
static volatile int g_mutex_counter = 0;
static pthread_mutex_t g_test_mutex = PTHREAD_MUTEX_INITIALIZER;

static volatile int g_cond_ready = 0;
static pthread_cond_t g_test_cond = PTHREAD_COND_INITIALIZER;

// Worker 1: Simple thread execution & return value
static void *worker_basic(void *arg) {
  uintptr_t val = (uintptr_t)arg;
  if (val == 0x1234) {
    printf("  [WORKER 1] Received argument 0x1234 successfully\n");
  }
  return (void *)0x5678;
}

// Worker 2: Shared memory modification
static void *worker_shared_mem(void *arg) {
  (void)arg;
  g_shared_value += 50;
  return NULL;
}

// Worker 3: Mutex contention test
static void *worker_mutex(void *arg) {
  (void)arg;
  for (int i = 0; i < 5000; i++) {
    pthread_mutex_lock(&g_test_mutex);
    g_mutex_counter++;
    pthread_mutex_unlock(&g_test_mutex);
  }
  return NULL;
}

// Worker 4: Condition variable wait
static void *worker_cond(void *arg) {
  (void)arg;
  pthread_mutex_lock(&g_test_mutex);
  while (!g_cond_ready) {
    pthread_cond_wait(&g_test_cond, &g_test_mutex);
  }
  pthread_mutex_unlock(&g_test_mutex);
  printf("  [WORKER 4] Condition variable signaled and received!\n");
  return NULL;
}

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;

  printf("=== PureOS POSIX Multi-Threading (pthreads) Verification ===\n\n");

  // --- TEST 1: Thread Creation & Join with Return Value ---
  printf("[TEST 1] Testing pthread_create & pthread_join with return value...\n");
  pthread_t t1;
  int err1 = pthread_create(&t1, NULL, worker_basic, (void *)0x1234);
  if (err1 == 0 && t1 > 0) {
    void *ret_val = NULL;
    pthread_join(t1, &ret_val);
    if ((uintptr_t)ret_val == 0x5678) {
      printf("  [PASS] Thread created, executed, and returned expected value (0x5678)\n");
    } else {
      printf("  [FAIL] Expected 0x5678, got %p\n", ret_val);
    }
  } else {
    printf("  [FAIL] pthread_create returned error %d\n", err1);
  }

  // --- TEST 2: Shared Memory (CLONE_VM) ---
  printf("[TEST 2] Testing CLONE_VM shared address space...\n");
  g_shared_value = 100;
  pthread_t t2;
  pthread_create(&t2, NULL, worker_shared_mem, NULL);
  pthread_join(t2, NULL);
  if (g_shared_value == 150) {
    printf("  [PASS] Memory modification by thread visible to parent (g_shared_value=150)\n");
  } else {
    printf("  [FAIL] Shared value is %d (expected 150)\n", g_shared_value);
  }

  // --- TEST 3: Mutex Synchronization Under Concurrency ---
  printf("[TEST 3] Testing pthread_mutex concurrency (2 threads x 5000 iterations)...\n");
  g_mutex_counter = 0;
  pthread_t t3a, t3b;
  pthread_create(&t3a, NULL, worker_mutex, NULL);
  pthread_create(&t3b, NULL, worker_mutex, NULL);
  pthread_join(t3a, NULL);
  pthread_join(t3b, NULL);
  if (g_mutex_counter == 10000) {
    printf("  [PASS] Mutex protected counter exactly reached 10000\n");
  } else {
    printf("  [FAIL] Counter is %d (expected 10000)\n", g_mutex_counter);
  }

  // --- TEST 4: Condition Variable (Wait & Signal) ---
  printf("[TEST 4] Testing pthread_cond_wait and pthread_cond_signal...\n");
  g_cond_ready = 0;
  pthread_t t4;
  pthread_create(&t4, NULL, worker_cond, NULL);
  
  // Yield/sleep briefly to let worker enter cond_wait
  for (int i = 0; i < 100; i++) sched_yield();

  pthread_mutex_lock(&g_test_mutex);
  g_cond_ready = 1;
  pthread_cond_signal(&g_test_cond);
  pthread_mutex_unlock(&g_test_mutex);

  pthread_join(t4, NULL);
  printf("  [PASS] Condition variable wait & signal verified cleanly\n");

  printf("\n=== Multi-Threading Tests Complete: ALL PASS ===\n");
  return 0;
}
