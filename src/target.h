#ifndef Z_TARGET_H
#define Z_TARGET_H

#include "z.h"

typedef enum { LINUX_OS, MACOS_OS, WINDOWS_OS, ANDROID_OS } TargetOS;

typedef struct Target {
    Str name, triple, layout;
    TargetOS os;
    bool arm;
    Str driver;
} Target;

const Target *host_target(void);
const Target *find_target(Str name);
void list_targets(void);
Module compile(Program *program, const Target *target);

#endif
