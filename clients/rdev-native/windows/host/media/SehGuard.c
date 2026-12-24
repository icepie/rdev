#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef struct TvSehCallResult {
    HRESULT hr;
    DWORD exceptionCode;
    int caught;
} TvSehCallResult;

__declspec(noinline) TvSehCallResult tv_seh_call_hr(HRESULT (*fn)(void*), void* ctx) {
    TvSehCallResult res;
    res.hr = S_OK;
    res.exceptionCode = 0;
    res.caught = 0;
#ifdef _MSC_VER
    DWORD code = 0;
    __try {
        res.hr = fn(ctx);
    } __except (code = GetExceptionCode(),
                (code != STATUS_STACK_OVERFLOW) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        res.exceptionCode = code;
        res.caught = 1;
        res.hr = E_FAIL;
    }
#else
    res.hr = fn(ctx);
#endif
    return res;
}
