#if defined(_MSC_VER) && defined(_HAS_EXCEPTIONS) && !_HAS_EXCEPTIONS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>

// Static libcpmt.lib and libcmt.lib are precompiled with /EHsc, so referencing
// their default throw helpers pulls the full C++ exception handler runtime
// (frame.obj, undname.obj, risctrnsctrl.obj, syserror.obj, throw.obj, etc.)
// into binaries built with /EHs-c- and _HAS_EXCEPTIONS=0. Provide fail-fast
// overrides so the linker drops all unused C++ EH machinery.
namespace std {
[[noreturn]] void __cdecl _Xlength_error(const char*) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xout_of_range(const char*) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xbad_alloc() {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xbad_function_call() {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xinvalid_argument(const char*) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xoverflow_error(const char*) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Xruntime_error(const char*) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Throw_Cpp_error(int) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl _Throw_C_error(int) {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
}  // namespace std

[[noreturn]] void __cdecl __scrt_throw_std_bad_alloc() {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
[[noreturn]] void __cdecl __scrt_throw_std_bad_array_new_length() {
  __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

#ifdef NDEBUG
// Precompiled /EHsc CRT routines (e.g. tlsdyn.obj, winapisupp.obj, xnotify.obj,
// atomic_wait.obj) still reference __CxxFrameHandler4 in their x64 unwind
// metadata even when the application compiles with /EHs-c- and never throws.
// Returning ExceptionContinueSearch (1) lets the OS SEH dispatcher continue
// normally while allowing the linker to drop frame.obj, undname.obj, and
// risctrnsctrl.obj. Guarded by NDEBUG so Debug builds linking static
// libucrt.lib (which pulls other symbols from risctrnsctrl.obj) stay LNK2005-free.
extern "C" EXCEPTION_DISPOSITION __cdecl __CxxFrameHandler4(
    void*, void*, void*, void*) {
  return ExceptionContinueSearch;
}
#endif
#endif
