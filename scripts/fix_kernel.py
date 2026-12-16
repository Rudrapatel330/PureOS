import sys

with open('src/kernel/kernel.c', 'r') as f:
    content = f.read()

# Add #include "ipc.h"
if '#include "ipc.h"' not in content:
    content = content.replace('#include "heap.h"\n', '#include "heap.h"\n#include "ipc.h"\n')

# Add IPC and wm_init after backbuffer allocation and winmgr_init
target = '  winmgr_init();\n'
new_code = '''  winmgr_init();

  // 5.5 IPC Systems
  print_serial("[INIT 7.5] IPC START\\n");
  shm_init();
  ipc_init();
  wm_init();
'''
if 'ipc_init();' not in content:
    content = content.replace(target, new_code)

with open('src/kernel/kernel.c', 'w') as f:
    f.write(content)

print("Patched kernel.c successfully.")
