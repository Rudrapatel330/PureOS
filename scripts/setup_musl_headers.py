with open('musl-1.2.5/arch/x86_64/bits/syscall.h.in', 'r') as f:
    content = f.read()

sys_lines = [l.replace('#define __NR_', '#define SYS_') for l in content.splitlines() if l.startswith('#define __NR_')]

with open('musl-1.2.5/include/bits/syscall.h', 'w') as f:
    f.write(content + '\n' + '\n'.join(sys_lines) + '\n')

with open('musl-1.2.5/src/internal/version.h', 'w') as f:
    f.write('#define VERSION "1.2.5"\n')

print("Generated bits/syscall.h and version.h successfully!")
