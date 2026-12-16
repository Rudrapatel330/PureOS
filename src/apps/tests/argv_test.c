#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "../../lib/libpure.h"

int main(int argc, char **argv) {
  printf("=== Argv Test Program ===\n");
  printf("argc = %d\n", argc);
  for (int i = 0; i < argc; i++) {
    printf("argv[%d] = %s\n", i, argv[i] ? argv[i] : "(null)");
  }

  if (argc > 1 && argv[1]) {
    int val = 0;
    char *p = argv[1];
    while (*p >= '0' && *p <= '9') {
      val = val * 10 + (*p - '0');
      p++;
    }
    printf("Exiting with status %d\n", val);
    return val;
  }

  printf("Exiting with default status 7\n");
  return 7;
}
