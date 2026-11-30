// SPDX-License-Identifier: MIT
// The CPU check of the helper and the FSDB converter. helper/build.sh and the converter's build (convert/fsdb/build.mk,
// convert/fsdb/build.sh) compile this file alone without -march (the rest of the program is built for x86-64-v3 on
// Linux x86-64), so it runs on any x86-64 CPU. It runs as a constructor ahead of every other static constructor of the
// program (priority 101), before main: a CPU without the x86-64-v3 instructions (AVX, AVX2, BMI1, BMI2, F16C,
// FMA, LZCNT, MOVBE, XSAVE) gets one plain line on stderr and exit status 3, never an illegal-instruction crash.
// Built only when WISP_CPU_V3 is defined (Linux x86-64 builds); other machines build none of it.
// (test build only, -DWISP_TEST_HOOKS: WISP_TEST_CPU_MISSING=1 answers as such a CPU)
#if defined(WISP_CPU_V3) && defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
#include <cerrno>
#include <cpuid.h>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace {
// the x86-64-v3 feature bits read with cpuid, and the OS's saving of the AVX registers (XCR0 bits 1 and 2) with xgetbv:
// any GCC or Clang compiles this (__builtin_cpu_supports("x86-64-v3") needs GCC 12 or newer)
bool hasV3() {
  unsigned a, b, c, d;
  if (!__get_cpuid(1, &a, &b, &c, &d)) return false;
  const bool fma = c & (1u << 12), movbe = c & (1u << 22), osxsave = c & (1u << 27), avx = c & (1u << 28), f16c = c & (1u << 29);
  if (!(fma && movbe && osxsave && avx && f16c)) return false;
  unsigned xlo, xhi; __asm__ volatile("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0)); (void)xhi;
  if ((xlo & 6u) != 6u) return false;
  if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return false;
  const bool bmi1 = b & (1u << 3), avx2 = b & (1u << 5), bmi2 = b & (1u << 8);
  if (!(bmi1 && avx2 && bmi2)) return false;
  if (!__get_cpuid(0x80000001u, &a, &b, &c, &d)) return false;
  return (c & (1u << 5)) != 0;   // LZCNT (ABM)
}
__attribute__((constructor(101))) void wispCpuCheck() {
  bool ok = hasV3();
#ifdef WISP_TEST_HOOKS
  if (const char *t = getenv("WISP_TEST_CPU_MISSING")) if (*t && *t != '0') ok = false;
#endif
  if (ok) return;
  // (one write: the program's name, then the line; the name is glibc's short invocation name)
  static const char msg[] = ": this build needs an x86-64 CPU with AVX2, BMI2 and FMA (x86-64-v3: Intel Haswell, AMD "
                            "Excavator or newer); this CPU lacks some of them. Build it without -march: helper/build.sh "
                            "with OPT=-O2; for the converter, the CPU note at the top of its build.mk.\n";
  char line[512]; size_t n = strnlen(program_invocation_short_name, 128);
  memcpy(line, program_invocation_short_name, n); memcpy(line + n, msg, sizeof msg - 1);
  ssize_t w = write(2, line, n + sizeof msg - 1); (void)w;
  _exit(3);
}
}  // namespace
#endif
