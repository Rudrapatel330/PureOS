import ctypes
import os

code = """
#include <stdio.h>
#include <string.h>

int main() {
    char lyrics_fetch_title[128] = "ONE PIECE \xe3\x80\x8c AMV \xe3\x80\x8d MISSING PIECE FROM  @JohnMichaelHowell ";
    char url[512];
    strcpy(url, "http://10.0.2.2:7862/ytlyrics?q=");
    int j = strlen(url);
    for (int i = 0; lyrics_fetch_title[i] && j < 511 - 3; i++) {
        unsigned char c = lyrics_fetch_title[i];
        if (c == ' ') {
            url[j++] = '+';
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            url[j++] = c;
        } else {
            const char *hex = "0123456789ABCDEF";
            url[j++] = '%';
            url[j++] = hex[c >> 4];
            url[j++] = hex[c & 15];
        }
    }
    url[j] = 0;
    printf("URL: %s\\n", url);
    return 0;
}
"""
with open("test.c", "w", encoding="utf-8") as f:
    f.write(code)

os.system("tools\\\\bin\\\\x86_64-elf-gcc.exe test.c -o test.elf")
os.system("tools\\\\bin\\\\x86_64-elf-objcopy.exe -O binary test.elf test.bin")
