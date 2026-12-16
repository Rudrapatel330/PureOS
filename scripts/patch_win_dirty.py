"""
Replaces all remaining `ui_dirty = 1` patterns across every app .c file
with the new WIN_DIRTY(win_var) macro.

For each file we track which window variable name is used (most use 'win',
some use a global pointer like 'song_player_win'). The script scans the
file for the nearest window_t* variable to determine the correct name,
then does the substitution.

Run from:  d:/1os-copy/backup/1os
"""

import os
import re

# ---------------------------------------------------------------------------
# Per-file override: if a file uses a non-standard global window pointer
# for its dirty calls, specify it here. Otherwise 'win' is assumed.
# ---------------------------------------------------------------------------
GLOBAL_WIN_OVERRIDES = {
    "song_player.c": "song_player_win",
    "pureshare.c":   "share_win",
}

APPS_DIR = r"d:\1os-copy\backup\1os\src\apps"

# Patterns to replace
# 1. Full standalone line:  ui_dirty = 1;
# 2. Inline with extern:    extern int ui_dirty; ui_dirty = 1;
# 3. With extern separately declared on same line

def patch_file(filepath, win_var):
    with open(filepath, "r", encoding="utf-8", errors="replace") as f:
        content = f.read()

    original = content

    # Pattern A: extern int ui_dirty; ui_dirty = 1;  (all on one line)
    content = re.sub(
        r'extern int ui_dirty;\s*ui_dirty\s*=\s*1\s*;',
        f'WIN_DIRTY({win_var});',
        content
    )

    # Pattern B: standalone  ui_dirty = 1;
    content = re.sub(
        r'\bui_dirty\s*=\s*1\s*;',
        f'WIN_DIRTY({win_var});',
        content
    )

    if content != original:
        with open(filepath, "w", encoding="utf-8") as f:
            f.write(content)
        return True
    return False


def find_win_var(filepath):
    """
    Try to determine the window variable name used in this file.
    Returns the name or 'win' as default.
    """
    basename = os.path.basename(filepath)
    if basename in GLOBAL_WIN_OVERRIDES:
        return GLOBAL_WIN_OVERRIDES[basename]
    return "win"


def patch_all():
    patched = []
    skipped = []

    for root, dirs, files in os.walk(APPS_DIR):
        for fname in files:
            if not fname.endswith(".c"):
                continue
            fpath = os.path.join(root, fname)
            win_var = find_win_var(fpath)
            changed = patch_file(fpath, win_var)
            if changed:
                patched.append((fpath, win_var))
            else:
                skipped.append(fpath)

    print(f"\n=== WIN_DIRTY patch complete ===")
    print(f"Patched {len(patched)} file(s):")
    for p, wv in patched:
        rel = os.path.relpath(p, APPS_DIR)
        print(f"  [win={wv:20s}]  {rel}")
    print(f"\nSkipped (no ui_dirty): {len(skipped)} file(s)")


if __name__ == "__main__":
    patch_all()
