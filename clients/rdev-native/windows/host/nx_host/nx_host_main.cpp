#include "Host.h"

#include <atomic>
#include <cstdio>

int main() {
    std::atomic_bool quitting{false};
    std::string error;
    if (!tv::serve(false, quitting, nullptr, nullptr, nullptr, &error)) {
        std::fprintf(stderr, "NX native desktop host failed: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
