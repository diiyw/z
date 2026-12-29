#ifndef Z_HOST_H
#define Z_HOST_H
#include "z.h"

int z_main(int argc, char **argv);
FILE *host_open(Str path, Str mode);
void host_mkdir(Str path);
Str host_temp_dir(void);
void host_remove(Str path, bool directory);
void protect_source(Str source, Str output);
bool has_program(Str command);
int execute(Str const *args);
#endif
