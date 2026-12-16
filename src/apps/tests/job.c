#include <stdio.h>
#include <stdint.h>
#include "../../lib/libpure.h"

static int parse_int(const char *s) {
  if (!s) return 1;
  int val = 0;
  while (*s >= '0' && *s <= '9') {
    val = val * 10 + (*s - '0');
    s++;
  }
  return val > 0 ? val : 1;
}

int main(int argc, char **argv) {
  int length = 1;
  if (argc > 1 && argv[1]) {
    length = parse_int(argv[1]);
  }

  // CPU-bound loop proportional to requested length
  volatile uint64_t counter = 0;
  uint64_t target = (uint64_t)length * 20000000ULL;
  for (volatile uint64_t i = 0; i < target; i++) {
    counter++;
  }

  pure_exit(0);
  return 0;
}
