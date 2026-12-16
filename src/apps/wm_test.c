#include "libpure.h"

// Isolated Ring-3 PureWM Client (AF_UNIX + memfd_create + MAP_SHARED + SCM_RIGHTS)
int main(void) {
  pure_printf("PureWM Ring-3 Client starting...\n");
  pure_printf("My PID: %d UID: %d\n", pure_getpid(), pure_getuid());

  int sock_fd = purewm_client_connect();
  if (sock_fd < 0) {
    pure_printf("Failed to connect to %s!\n", PUREWM_SOCKET_PATH);
    return 1;
  }

  const int W = 320;
  const int H = 200;
  const uint32_t surface_id = 1;
  const uint32_t pool_id = 1;
  uint32_t stride = (uint32_t)(W * 4);
  uint32_t pool_bytes = (uint32_t)H * stride;

  if (purewm_client_create_surface(sock_fd, surface_id, W, H, 0, "PureWM Demo") < 0) {
    pure_printf("Failed to create surface!\n");
    pure_close(sock_fd);
    return 1;
  }

  int mfd = pure_memfd_create("purewm_demo", MFD_ALLOW_SEALING);
  if (mfd < 0 || pure_ftruncate(mfd, pool_bytes) < 0 ||
      pure_fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) {
    pure_printf("Failed to initialize sealed memfd SHM pool!\n");
    pure_close(sock_fd);
    return 1;
  }

  uint32_t *fb = (uint32_t *)pure_mmap_memfd(mfd, pool_bytes, PROT_READ | PROT_WRITE, 0);
  if (!fb) {
    pure_printf("Failed to map shared memfd framebuffer!\n");
    pure_close(mfd);
    pure_close(sock_fd);
    return 1;
  }

  if (purewm_client_create_pool(sock_fd, pool_id, mfd, pool_bytes) < 0) {
    pure_printf("Failed to transfer SHM FD via SCM_RIGHTS!\n");
    pure_close(mfd);
    pure_close(sock_fd);
    return 1;
  }

  // Paint initial zero-copy gradient directly into shared memfd frames
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      uint32_t r = (uint32_t)((x * 255) / W);
      uint32_t g = (uint32_t)((y * 255) / H);
      fb[y * W + x] = 0xFF000000U | (r << 16) | (g << 8) | 0xA0U;
    }
  }
  purewm_client_commit_buffer(sock_fd, surface_id, pool_id, 0, W, H, (int)stride,
                              0, 0, W, H, 1);

  purewm_wire_hdr_t hdr;
  uint8_t payload[64];
  int running = 1;
  while (running) {
    int r = purewm_client_poll_event(sock_fd, &hdr, payload, sizeof(payload));
    if (r > 0) {
      if (hdr.opcode == PUREWM_EVT_CLOSE) {
        running = 0;
      } else if (hdr.opcode == PUREWM_EVT_KEY) {
        int32_t *kev = (int32_t *)payload;
        if (kev[1] == 27) running = 0; // ESC exits cleanly
      }
    } else {
      pure_sleep(16);
    }
  }

  pure_close(mfd);
  pure_close(sock_fd);
  return 0;
}
