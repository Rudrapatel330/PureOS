
#include <stdio.h>
#include <string.h>

int main() {
    char lyrics_fetch_title[128] = "ONE PIECE ã AMV ã MISSING PIECE FROM  @JohnMichaelHowell ";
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
    printf("URL: %s\n", url);
    return 0;
}
