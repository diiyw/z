#include "host.h"
#include "target.h"
#include <errno.h>

static Str help =
    "Z 0.1.0\n"
    "  z targets                            List supported targets and native host\n"
    "  z check    source.z [--layout]       Type-check and show the memory plan\n"
    "  z build    source.z [-o output]      Link an executable with the C runtime\n"
    "  z run      source.z [-- args...]     Build and run for the native host\n"
    "  z emit-ir  source.z [-o output.ll]   Emit LLVM IR (default stdout)\n"
    "  z emit-obj source.z [-o output.o]    Emit an object without the runtime\n\n"
    "  --target NAME    Target from 'z targets', LLVM triple or native (default)\n"
    "  --cc PATH        Target C compiler for the runtime and link (build/run)\n"
    "  --sysroot PATH   Pass a target SDK/sysroot to that compiler (build/run)\n\n"
    "Runtime: Z_TEMP_INITIAL=64KiB Z_DYNAMIC_LIMIT=16MiB Z_STATS=1\n"
    "Compiler: Z_CLANG=clang Z_CC=<target compiler> ANDROID_NDK_HOME=<NDK>";

typedef enum { CHECK, BUILD, RUN, IR, OBJECT } Action;
typedef struct {
    Action action;
    const Target *target;
    Str source, output, cc, sysroot;
    bool layout;
    int argc;
    char **argv;
} Options;

static Str option_value(int argc, char **argv, int *index, Str option) {
    Str arg = argv[*index];
    size_t n = strlen(option);
    if (eq(arg, option)) {
        if (++*index < argc && *argv[*index]) return argv[*index];
        die("missing value for %s", option);
    }
    if (!strncmp(arg, option, n) && arg[n] == '=') {
        if (!arg[n + 1]) die("missing value for %s", option);
        return arg + n + 1;
    }
    return NULL;
}

static Options options(int argc, char **argv) {
    Options o = {0};
    Str cmd = argv[1];
    if (eq(cmd, "check")) o.action = CHECK;
    else if (eq(cmd, "build")) o.action = BUILD;
    else if (eq(cmd, "run")) o.action = RUN;
    else if (eq(cmd, "emit-ir")) o.action = IR;
    else if (eq(cmd, "emit-obj")) o.action = OBJECT;
    else die("%s", help);
    for (int i = 2; i < argc; i++) {
        Str arg = argv[i], value;
        if (eq(arg, "--") && o.action == RUN) {
            o.argc = argc - i - 1;
            o.argv = argv + i + 1;
            break;
        } else if ((value = option_value(argc, argv, &i, "--target"))) {
            if (o.target) die("duplicate --target");
            o.target = find_target(value);
        } else if ((value = option_value(argc, argv, &i, "--cc"))) {
            if (o.cc) die("duplicate --cc");
            o.cc = value;
        } else if ((value = option_value(argc, argv, &i, "--sysroot"))) {
            if (o.sysroot) die("duplicate --sysroot");
            o.sysroot = value;
        } else if ((value = option_value(argc, argv, &i, "-o"))) {
            if (o.output) die("duplicate -o");
            o.output = value;
        } else if (eq(arg, "--layout") && o.action == CHECK) {
            o.layout = true;
        } else if (*arg == '-') {
            die("unknown option '%s' for %s", arg, cmd);
        } else if (!o.source) {
            o.source = arg;
        } else {
            die("unexpected argument '%s'", arg);
        }
    }
    if (!o.source) die("missing Z source file");
    if (!o.target) o.target = host_target();
    if (o.action == RUN && o.target != host_target())
        die("cannot run %s on %s. Use 'z build' to cross-compile", o.target->name, host_target()->name);
    if ((o.action == RUN || o.action == CHECK) && o.output) die("%s does not accept -o", cmd);
    if (o.action != BUILD && o.action != RUN && (o.sysroot || o.cc))
        die("--cc and --sysroot apply only to build and run");
    return o;
}

static Str read_source(Str path) {
    FILE *f = host_open(path, "rb");
    if (!f) die("%s: %s", path, strerror(errno));
    Buf source = {0};
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f))) {
        if (memchr(chunk, 0, n)) die("%s: unexpected NUL in source", path);
        write_bytes(&source, chunk, n);
    }
    if (ferror(f)) die("%s: %s", path, strerror(errno));
    fclose(f);
    return source.len ? source.data : "";
}

static void write_file(Str path, Str data) {
    FILE *f = host_open(path, "wb");
    if (!f) die("%s: %s", path, strerror(errno));
    if (fputs(data, f) == EOF || fclose(f)) die("%s: %s", path, strerror(errno));
}

static Str temp_dir, ir_path, c_path, obj_path, run_path;

static void cleanup(void) {
    if (run_path) host_remove(run_path, false);
    if (obj_path) host_remove(obj_path, false);
    if (ir_path) host_remove(ir_path, false);
    if (c_path) host_remove(c_path, false);
    if (temp_dir) host_remove(temp_dir, true);
    free_arena();
}

static Str file_name(Str path) {
    Str base = path;
    for (Str p = path; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    return base;
}

static Str default_output(const Options *o) {
    Str base = file_name(o->source);
    Str dot = strrchr(base, '.');
    Str stem = dot && dot != base ? copy_n(base, (size_t)(dot - base)) : base;
    Str dir = "build";
    host_mkdir(dir);
    if (o->target != host_target()) {
        dir = fmt("%s/%s", dir, o->target->name);
        host_mkdir(dir);
    }
    bool windows = o->target->os == WINDOWS_OS;
    Str suffix = o->action == OBJECT ? (windows ? ".obj" : ".o") : (windows ? ".exe" : "");
    return fmt("%s/%s%s", dir, stem, suffix);
}

static Str backend(void) {
    Str clang = getenv("Z_CLANG");
    return clang && *clang ? clang : "clang";
}

static void emit_object(const Target *target, Str output) {
    Str args[12];
    size_t i = 0;
    args[i++] = backend();
    args[i++] = fmt("--target=%s", target->triple);
    args[i++] = "-O2";
    if (target->os != WINDOWS_OS) args[i++] = "-fPIC";
    args[i++] = "-c";
    args[i++] = ir_path;
    args[i++] = "-o";
    args[i++] = output;
    args[i] = NULL;
    if (execute(args)) die("could not generate object for %s with %s", target->name, args[0]);
}

static Str ndk_clang(void) {
    Str root = getenv("ANDROID_NDK_HOME");
    if (!root || !*root) root = getenv("ANDROID_NDK_ROOT");
    if (!root || !*root) return NULL;
    Str platform = host_target()->os == WINDOWS_OS ? "windows-x86_64" :
                   host_target()->os == MACOS_OS ? "darwin-x86_64" : "linux-x86_64";
    return fmt("%s/toolchains/llvm/prebuilt/%s/bin/clang%s", root, platform,
               host_target()->os == WINDOWS_OS ? ".exe" : "");
}

static void link_executable(const Options *o, Str output) {
    const Target *t = o->target;
    Str cc = o->cc ? o->cc : getenv("Z_CC");
    bool set_triple = false;
    if (cc && *cc) {
        // Generic Clang needs an explicit target. Cross GCC and SDK wrappers
        // select their own target and may not understand Clang's --target.
        Str name = file_name(cc);
        set_triple = eq(name, "clang") || eq(name, "clang.exe") || !strncmp(name, "clang-", 6);
    } else {
        Str ndk = t->os == ANDROID_OS ? ndk_clang() : NULL;
        if (ndk) {
            cc = ndk;
            set_triple = true;
        } else if ((t != host_target() || t->os == WINDOWS_OS) && has_program(t->driver)) {
            cc = t->driver;
        } else {
            cc = backend();
            set_triple = true;
        }
    }

    Str args[20];
    size_t i = 0;
    args[i++] = cc;
    if (set_triple) args[i++] = fmt("--target=%s", t->triple);
    if (o->sysroot) args[i++] = fmt("--sysroot=%s", o->sysroot);
    args[i++] = "-O2";
    args[i++] = "-std=c11";
    args[i++] = t->arm ? "-DZ_ARM64" : "-DZ_X64";
    switch (t->os) {
    case WINDOWS_OS:
        args[i++] = "-DZ_WINDOWS";
        args[i++] = "-municode";
        break;
    case MACOS_OS:
        args[i++] = "-DZ_MACOS";
        args[i++] = "-mmacosx-version-min=11.0";
        break;
    case LINUX_OS: args[i++] = "-DZ_LINUX"; break;
    case ANDROID_OS: args[i++] = "-DZ_ANDROID"; break;
    }
    args[i++] = obj_path;
    args[i++] = c_path;
    args[i++] = "-o";
    args[i++] = output;
    args[i] = NULL;
    if (execute(args))
        die("link for %s failed with '%s'. Check the target SDK and linker, set --cc "
            "(e.g. %s) or use 'z emit-obj' without the runtime", t->name, cc, t->driver);
}

static int build(const Options *o, Module *m) {
    temp_dir = host_temp_dir();
    ir_path = fmt("%s/app.ll", temp_dir);
    write_file(ir_path, m->ir.data);
    if (o->action == OBJECT) {
        emit_object(o->target, o->output);
    } else {
        obj_path = fmt("%s/app.o", temp_dir);
        emit_object(o->target, obj_path);
        c_path = fmt("%s/runtime.c", temp_dir);
        write_file(c_path, z_runtime);
        if (o->action == RUN) {
            run_path = fmt("%s/program%s", temp_dir, o->target->os == WINDOWS_OS ? ".exe" : "");
            link_executable(o, run_path);
            Str *args = alloc_zero(((size_t)o->argc + 2) * sizeof(*args));
            args[0] = run_path;
            for (int i = 0; i < o->argc; i++) args[i + 1] = o->argv[i];
            return execute(args);
        }
        link_executable(o, o->output);
    }
    printf("%sBuilt %s\n", m->report.data, o->output);
    return 0;
}

int z_main(int argc, char **argv) {
    if (atexit(cleanup)) die("cannot register cleanup");
    if (argc < 2 || eq(argv[1], "-h") || eq(argv[1], "--help")) {
        puts(help);
        return 0;
    }
    if (eq(argv[1], "-V") || eq(argv[1], "--version")) { puts("z 0.1.0"); return 0; }
    if (eq(argv[1], "targets") && argc == 2) { list_targets(); return 0; }

    Options o = options(argc, argv);
    Str text = read_source(o.source);
    set_source(o.source, text);
    Program p = parse(text);
    Module m = compile(&p, o.target);
    if ((o.action == BUILD || o.action == OBJECT) && !o.output) o.output = default_output(&o);
    if (o.action == BUILD && o.target->os == WINDOWS_OS) {
        if (!strchr(file_name(o.output), '.')) o.output = fmt("%s.exe", o.output);
    }
    if (o.output) protect_source(o.source, o.output);
    if (o.action == CHECK) {
        fputs(m.report.data, stdout);
        if (o.layout) printf("\n%s", m.layout.data);
    } else if (o.action == IR) {
        if (o.output) write_file(o.output, m.ir.data);
        else fputs(m.ir.data, stdout);
    } else {
        return build(&o, &m);
    }
    return 0;
}
