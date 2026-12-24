#include "host/tr_serve_error_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static size_t read_all(FILE *f, char *buf, size_t cap) {
    fflush(f);
    rewind(f);
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    return n;
}

int main(void) {
    char buf[1024];

    /* Control characters, ANSI escapes, and C1 controls are sanitized to a single clean line */
    FILE *f = tmpfile();
    CHECK(f != NULL);
    const char *dirty = "line1\r\n\t\x1b[31mred\x07\x7f\x9b" "2J\x9d" "0;t\xc2\x9b" "H  line2\n";
    CHECK(tr_serve_log_error_if_changed(f, "", dirty));
    size_t n = read_all(f, buf, sizeof(buf));
    CHECK(n > 0);
    size_t newlines = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)buf[i];
        if (c == '\n') {
            newlines++;
            CHECK(i == n - 1);
        } else {
            CHECK(c >= 0x20U && c < 0x7fU);
        }
    }
    CHECK(newlines == 1);
    CHECK(strstr(buf, "line1 [31mred2J0;tH line2") != NULL);
    fclose(f);

    puts("test_serve_error_log: all checks passed");
    return 0;
}
