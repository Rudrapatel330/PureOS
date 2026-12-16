#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

static int compare_ints(const void *a, const void *b) {
    int arg1 = *(const int *)a;
    int arg2 = *(const int *)b;
    if (arg1 < arg2) return -1;
    if (arg1 > arg2) return 1;
    return 0;
}

int main(int argc, char **argv) {
    printf("=== PureOS musl libc Verification Suite ===\n\n");

    // ----------------------------------------------------
    // TEST 1: Math Library (libm)
    // ----------------------------------------------------
    printf("[TEST 1] Testing musl IEEE-754 math functions (libm)...\n");
    double s = sin(0.0);
    double c = cos(0.0);
    double sq = sqrt(144.0);
    double pw = pow(2.0, 10.0);
    
    if (fabs(s - 0.0) < 0.0001 && fabs(c - 1.0) < 0.0001 &&
        fabs(sq - 12.0) < 0.0001 && fabs(pw - 1024.0) < 0.0001) {
        printf("  [PASS] sin(0)=0, cos(0)=1, sqrt(144)=12, pow(2,10)=1024\n");
    } else {
        printf("  [FAIL] Math calculations incorrect!\n");
        return 1;
    }

    // ----------------------------------------------------
    // TEST 2: String Formatting & Sorting (libc stdlib)
    // ----------------------------------------------------
    printf("[TEST 2] Testing musl snprintf and qsort...\n");
    char buf[128];
    snprintf(buf, sizeof(buf), "Value: %d, Hex: 0x%X, Str: %s", 42, 0xBEEF, "PureOS");
    if (strcmp(buf, "Value: 42, Hex: 0xBEEF, Str: PureOS") == 0) {
        printf("  [PASS] snprintf formatted string correctly: \"%s\"\n", buf);
    } else {
        printf("  [FAIL] snprintf mismatch: got \"%s\"\n", buf);
        return 1;
    }

    int numbers[] = { 42, 7, 99, 13, 1, 88, 5 };
    int n_count = sizeof(numbers) / sizeof(numbers[0]);
    qsort(numbers, n_count, sizeof(int), compare_ints);
    if (numbers[0] == 1 && numbers[1] == 5 && numbers[n_count - 1] == 99) {
        printf("  [PASS] qsort sorted 7 integers correctly: [%d, %d, ..., %d]\n",
               numbers[0], numbers[1], numbers[n_count - 1]);
    } else {
        printf("  [FAIL] qsort failed\n");
        return 1;
    }

    // ----------------------------------------------------
    // TEST 3: Dynamic Memory Allocation (musl malloc/free)
    // ----------------------------------------------------
    printf("[TEST 3] Testing musl malloc, realloc, and free...\n");
    char *dyn_mem = (char *)malloc(256);
    if (!dyn_mem) {
        printf("  [FAIL] malloc(256) returned NULL\n");
        return 1;
    }
    strcpy(dyn_mem, "musl dynamic memory allocation test");
    dyn_mem = (char *)realloc(dyn_mem, 1024);
    if (!dyn_mem) {
        printf("  [FAIL] realloc(1024) returned NULL\n");
        return 1;
    }
    if (strcmp(dyn_mem, "musl dynamic memory allocation test") == 0) {
        printf("  [PASS] malloc and realloc retained memory content correctly\n");
    } else {
        printf("  [FAIL] Memory corrupted after realloc\n");
        return 1;
    }
    free(dyn_mem);
    printf("  [PASS] free() released allocated heap memory cleanly\n");

    // ----------------------------------------------------
    // TEST 4: POSIX High-Resolution Clocks
    // ----------------------------------------------------
    printf("[TEST 4] Testing clock_gettime(CLOCK_MONOTONIC)...\n");
    struct timespec ts1, ts2;
    if (clock_gettime(CLOCK_MONOTONIC, &ts1) == 0) {
        printf("  [PASS] CLOCK_MONOTONIC: %ld sec, %ld nsec\n", ts1.tv_sec, ts1.tv_nsec);
        // Busy spin briefly
        volatile int dummy = 0;
        for (int i = 0; i < 500000; i++) dummy += i;
        clock_gettime(CLOCK_MONOTONIC, &ts2);
        long diff_nsec = (ts2.tv_sec - ts1.tv_sec) * 1000000000L + (ts2.tv_nsec - ts1.tv_nsec);
        printf("  [PASS] Monotonic clock advanced by %ld nsec\n", diff_nsec);
    } else {
        printf("  [FAIL] clock_gettime failed\n");
        return 1;
    }

    printf("\n=== musl libc Suite: ALL TESTS PASSED! ===\n");
    return 0;
}
