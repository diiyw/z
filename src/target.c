#include "target.h"

// These layouts match Clang's LLVM modules for the eight 64-bit targets.
// All Z scalar, pointer and aggregate fields have the same ABI alignment on
// these targets. Adding a 32-bit target also requires changing the runtime ABI.
#define ELF_X64 "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
#define ELF_ARM "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"
#define MACH_X64 "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
#define MACH_ARM "e-m:o-i64:64-i128:128-n32:64-S128"
#define COFF_X64 "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
#define COFF_ARM "e-m:w-p:64:64-i32:32-i64:64-i128:128-n32:64-S128"

static const Target targets[] = {
    {"linux-x64", "x86_64-pc-linux-gnu", ELF_X64, LINUX_OS, false, "x86_64-linux-gnu-gcc"},
    {"linux-arm64", "aarch64-unknown-linux-gnu", ELF_ARM, LINUX_OS, true, "aarch64-linux-gnu-gcc"},
    {"macos-x64", "x86_64-apple-macosx11.0.0", MACH_X64, MACOS_OS, false, "o64-clang"},
    {"macos-arm64", "arm64-apple-macosx11.0.0", MACH_ARM, MACOS_OS, true, "oa64-clang"},
    {"windows-x64", "x86_64-w64-windows-gnu", COFF_X64, WINDOWS_OS, false, "x86_64-w64-mingw32-gcc"},
    {"windows-arm64", "aarch64-w64-windows-gnu", COFF_ARM, WINDOWS_OS, true, "aarch64-w64-mingw32-clang"},
    {"android-x64", "x86_64-unknown-linux-android24", ELF_X64, ANDROID_OS, false, "x86_64-linux-android24-clang"},
    {"android-arm64", "aarch64-unknown-linux-android24", ELF_ARM, ANDROID_OS, true, "aarch64-linux-android24-clang"},
};

const Target *host_target(void) {
#if defined(__ANDROID__)
    TargetOS os = ANDROID_OS;
#elif defined(__APPLE__)
    TargetOS os = MACOS_OS;
#elif defined(_WIN32)
    TargetOS os = WINDOWS_OS;
#elif defined(__linux__)
    TargetOS os = LINUX_OS;
#else
#error Unsupported host operating system
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    bool arm = true;
#elif defined(__x86_64__) || defined(_M_X64)
    bool arm = false;
#else
#error The compiler requires an x86-64 or ARM64 host
#endif
    for (size_t i = 0; i < COUNT(targets); i++)
        if (targets[i].os == os && targets[i].arm == arm) return &targets[i];
    die("unsupported host");
}

const Target *find_target(Str name) {
    if (eq(name, "native")) return host_target();
    for (size_t i = 0; i < COUNT(targets); i++) {
        const Target *t = &targets[i];
        if (eq(name, t->name) || eq(name, t->triple)) return t;
        Str arch = t->arm ? "aarch64" : "x86_64";
        Str os = copy_n(t->name, strcspn(t->name, "-"));
        if (eq(name, fmt("%s-%s", os, arch)) || eq(name, fmt("%s-%s", arch, os)) ||
            eq(name, fmt("%s-%s", t->arm ? "arm64" : "x64", os))) return t;
        if (t->os == LINUX_OS && (eq(name, fmt("%s-linux-gnu", arch)) ||
            eq(name, fmt("%s-unknown-linux-gnu", arch)))) return t;
        if (t->os == WINDOWS_OS && (eq(name, fmt("%s-w64-mingw32", arch)) ||
            eq(name, fmt("%s-windows-gnu", arch)) ||
            eq(name, fmt("%s-pc-windows-gnu", arch)))) return t;
        if (t->os == MACOS_OS && (eq(name, fmt("%s-apple-darwin", arch)) ||
            (t->arm && eq(name, "arm64-apple-darwin")))) return t;
        if (t->os == ANDROID_OS && eq(name, fmt("%s-linux-android24", arch))) return t;
    }
    die("unsupported target '%s'. Use 'z targets' to list supported targets", name);
}

void list_targets(void) {
    printf("%-16s %-34s %s\n", "Target", "LLVM triple", "Cross compiler");
    for (size_t i = 0; i < COUNT(targets); i++) {
        const Target *t = &targets[i];
        printf("%-16s %-34s %s%s\n", t->name, t->triple, t->driver,
               t == host_target() ? " (native)" : "");
    }
}
