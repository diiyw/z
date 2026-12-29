#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "host.h"
#include <errno.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>

static wchar_t *wide(Str s) {
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (!len) die("invalid UTF-8 in path or argument");
    wchar_t *result = alloc_zero((size_t)len * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, result, len);
    return result;
}

static char *utf8(const wchar_t *s) {
    int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
    if (!len) die("invalid UTF-16 in path or argument");
    char *result = alloc_zero((size_t)len);
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, result, len, NULL, NULL);
    return result;
}

int wmain(int argc, wchar_t **argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    char **args = alloc_zero(((size_t)argc + 1) * sizeof(*args));
    for (int i = 0; i < argc; i++) args[i] = utf8(argv[i]);
    return z_main(argc, args);
}

FILE *host_open(Str path, Str mode) { return _wfopen(wide(path), wide(mode)); }

void host_mkdir(Str path) {
    if (_wmkdir(wide(path)) && errno != EEXIST) die("%s: %s", path, strerror(errno));
}

Str host_temp_dir(void) {
    wchar_t root[MAX_PATH + 1];
    DWORD n = GetTempPathW(COUNT(root), root);
    if (!n || n >= COUNT(root)) die("cannot locate the temporary directory");
    Str dir = utf8(root);
    for (int i = 0; i < 128; i++) {
        Str path = fmt("%sz-%lu-%d", dir, GetCurrentProcessId(), i);
        if (CreateDirectoryW(wide(path), NULL)) return path;
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    die("cannot create temporary directory (Windows error %lu)", GetLastError());
}

void host_remove(Str path, bool directory) {
    if (directory) _wrmdir(wide(path));
    else _wunlink(wide(path));
}

static bool file_identity(Str path, BY_HANDLE_FILE_INFORMATION *info) {
    HANDLE f = CreateFileW(wide(path), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = GetFileInformationByHandle(f, info) != 0;
    CloseHandle(f);
    if (!ok) die("cannot identify file '%s'", path);
    return true;
}

void protect_source(Str source, Str output) {
    BY_HANDLE_FILE_INFORMATION a, b;
    if (!file_identity(source, &a)) die("cannot identify source '%s'", source);
    if (file_identity(output, &b) && a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
        a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow)
        die("output would overwrite source");
}

bool has_program(Str command) {
    return SearchPathW(NULL, wide(command), L".exe", 0, NULL, NULL) != 0;
}

// _wspawnvp joins strings into one command line. Quote arguments with CRT
// rules so empty values, spaces and trailing backslashes survive.
static const wchar_t *quote(Str s) {
    Buf out = {0};
    append(&out, "\"");
    for (;;) {
        size_t backslashes = strspn(s, "\\");
        s += backslashes;
        size_t n = backslashes;
        if (!*s || *s == '"') n *= 2;
        if (*s == '"') n++;
        for (size_t i = 0; i < n; i++) write_bytes(&out, "\\", 1);
        if (!*s) break;
        write_bytes(&out, s++, 1);
    }
    append(&out, "\"");
    return wide(out.data);
}

int execute(Str const *args) {
    size_t len = 0;
    while (args[len]) len++;
    const wchar_t **list = alloc_zero((len + 1) * sizeof(*list));
    for (size_t i = 0; i < len; i++) list[i] = quote(args[i]);
    intptr_t status = _wspawnvp(_P_WAIT, wide(args[0]), list);
    if (status == -1) die("could not run %s: %s", args[0], strerror(errno));
    return (int)status;
}

#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) { return z_main(argc, argv); }
FILE *host_open(Str path, Str mode) { return fopen(path, mode); }

void host_mkdir(Str path) {
    if (mkdir(path, 0777) && errno != EEXIST) die("%s: %s", path, strerror(errno));
}

Str host_temp_dir(void) {
    Str root = getenv("TMPDIR");
    if (!root || !*root) root = "/tmp";
    char *pattern = (char *)fmt("%s/z-XXXXXX", root);
    if (!mkdtemp(pattern)) die("temporary directory: %s", strerror(errno));
    return pattern;
}

void host_remove(Str path, bool directory) {
    if (directory) rmdir(path);
    else unlink(path);
}

bool has_program(Str command) {
    if (strchr(command, '/')) return access(command, X_OK) == 0;
    Str p = getenv("PATH");
    while (p) {
        Str colon = strchr(p, ':');
        Str dir = colon ? copy_n(p, (size_t)(colon - p)) : p;
        if (!access(fmt("%s/%s", *dir ? dir : ".", command), X_OK)) return true;
        p = colon ? colon + 1 : NULL;
    }
    return false;
}

void protect_source(Str source, Str output) {
    struct stat in, out;
    if (stat(source, &in)) die("%s: %s", source, strerror(errno));
    if (!stat(output, &out) && in.st_dev == out.st_dev && in.st_ino == out.st_ino)
        die("output would overwrite source");
}

int execute(Str const *args) {
    pid_t child = fork();
    if (child < 0) die("fork: %s", strerror(errno));
    if (!child) {
        execvp(args[0], (char *const *)args);
        fprintf(stderr, "z: could not run %s: %s\n", args[0], strerror(errno));
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) die("waitpid: %s", strerror(errno));
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

#endif
