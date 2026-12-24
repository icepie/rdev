#ifndef TAILRTC_TEST_COMMON_H
#define TAILRTC_TEST_COMMON_H

#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,    \
                    #cond);                                                       \
            abort();                                                              \
        }                                                                         \
    } while (0)

#endif /* TAILRTC_TEST_COMMON_H */
