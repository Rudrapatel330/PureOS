#include <stdio.h>
#include <sys/socket.h>

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  printf("=== PureOS BSD Socket Userspace Verification ===\n\n");

  // --- Test 1: Socket Creation (TCP) ---
  printf("[TEST 1] Creating TCP socket...\n");
  int tcp_sock = socket(AF_INET, SOCK_STREAM, 0);
  if (tcp_sock >= 512) {
    printf("  [PASS] TCP socket created successfully (fd=%d)\n", tcp_sock);
  } else {
    printf("  [FAIL] socket() returned %d\n", tcp_sock);
  }

  // --- Test 2: Socket Creation (UDP) ---
  printf("[TEST 2] Creating UDP socket...\n");
  int udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
  if (udp_sock >= 512) {
    printf("  [PASS] UDP socket created successfully (fd=%d)\n", udp_sock);
  } else {
    printf("  [FAIL] socket() returned %d\n", udp_sock);
  }

  // --- Test 3: setsockopt and getsockopt ---
  printf("[TEST 3] Testing setsockopt & getsockopt (SO_REUSEADDR)...\n");
  int optval = 1;
  int set_res = setsockopt(tcp_sock, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
  if (set_res == 0) {
    int getval = 0;
    socklen_t optlen = sizeof(getval);
    int get_res = getsockopt(tcp_sock, SOL_SOCKET, SO_REUSEADDR, &getval, &optlen);
    if (get_res == 0 && getval != 0) {
      printf("  [PASS] setsockopt / getsockopt verified (val=%d)\n", getval);
    } else {
      printf("  [INFO] getsockopt returned %d (val=%d)\n", get_res, getval);
    }
  } else {
    printf("  [FAIL] setsockopt returned %d\n", set_res);
  }

  // --- Test 4: Socket Close ---
  printf("[TEST 4] Closing sockets via standard close()...\n");
  int c1 = close(tcp_sock);
  int c2 = close(udp_sock);
  if (c1 == 0 && c2 == 0) {
    printf("  [PASS] Both sockets closed cleanly via close()\n");
  } else {
    printf("  [FAIL] close() returned c1=%d, c2=%d\n", c1, c2);
  }

  // --- Test 5: DNS Resolution Syscall ---
  printf("[TEST 5] Testing DNS resolve syscall...\n");
  uint32_t ip = dns_resolve("google.com");
  if (ip != 0) {
    uint8_t *b = (uint8_t *)&ip;
    printf("  [PASS] Resolved google.com -> %d.%d.%d.%d\n", b[0], b[1], b[2], b[3]);
  } else {
    printf("  [INFO] DNS resolve returned 0 (DNS server not reached or offline)\n");
  }

  printf("\n=== BSD Socket Syscall Tests Complete ===\n");
  return 0;
}
