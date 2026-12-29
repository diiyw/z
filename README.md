# Z

Z 是一门没有类、GC 和所有权转移的强静态类型语言。当前实现是一个可运行的单线程原型。编译器前端和运行时均采用 C11 实现。前端生成指定平台的 LLVM IR，Clang 负责生成目标文件，最后由目标平台的 C 工具链编译并链接内嵌运行时。

[设计草案](DESIGN.md) 描述长期目标。下面的示例和命令适用于当前版本。

## 从这里开始

在项目根目录运行 `make`，生成编译器 `./z` 和语言服务器 `./z-lsp`。Windows 下为 `z.exe` 和 `z-lsp.exe`。构建使用 GNU Make、支持 C11 的 GCC 或 Clang，以及 `od` 和 `awk`。Windows 下可使用 MSYS2 和 MinGW-w64。`check` 和 `emit-ir` 可以独立使用。生成目标文件和可执行程序需要 Clang，已在 Clang/LLVM 18 上验证。

可以用 `make CC=clang` 选择编译前端的 C 编译器，用 `Z_CLANG` 指定编译 Z 程序时调用的 Clang 路径。

```sh
make
./z run examples/hello.z
./z run examples/point.z
```

[hello.z](examples/hello.z) 展示函数、类型推导和循环。[point.z](examples/point.z) 展示用普通函数处理按值复制的结构体。

```text
struct Point {
    x: i32
    y: i32
}

fn offset(p: Point, dx: i32) -> Point {
    return Point { x: p.x + dx, y: p.y }
}

fn main() {
    let p = Point { x: 10, y: 20 }
    print(offset(p, 3).x)
}
```

`print` 每次输出一行，以上程序输出 `13`。`let` 绑定不可重新赋值，`var` 允许修改。结构体先声明后使用，所有字段必须初始化。可以用 `var p: Point = zero` 对整个结构体做零初始化。

## 编辑器支持

`make lsp` 可以单独构建语言服务器。它由 C11 实现，直接调用与 `z check` 相同的编译器代码，分析编辑器提供的文本。使用时只需复制 `z-lsp`，无需安装编译器或 Clang。服务不会执行 Z 程序或写回源文件。

在支持 LSP 的编辑器中，把 `*.z` 关联到语言 ID `z`，启动命令设为 `z-lsp` 的绝对路径，参数为 `--stdio`。服务通过标准输入输出交换 JSON-RPC 消息，直接从终端启动会等待客户端连接。

使用 Neovim 时，在 `init.lua` 加入下面一行，把路径改成当前仓库的绝对路径。[接入脚本](editors/neovim.lua) 会自动定位项目根目录的 `z-lsp`。

```lua
dofile("/path/to/z/editors/neovim.lua")
```

打开 [point.z](examples/point.z)，把 `moved.x` 改为 `moved.`，可用 `Ctrl-X Ctrl-O` 查看字段补全。光标放在 `offset` 上运行 `:lua vim.lsp.buf.hover()`，可查看函数签名、自身的帧大小和包含被调函数的帧峰值。

| 功能 | 当前支持 |
| --- | --- |
| 实时诊断 | 打开、修改、保存时检查语法、类型、资源和调用图，修复或关闭文件时清除诊断 |
| 补全与签名 | 关键字、内置类型、当前可见的变量和函数、结构体字段、`.len`、`file.`、`mem.`、`args.` 和调用参数提示 |
| 悬停 | 变量类型、函数签名、函数帧大小和峰值、结构体大小和对齐 |
| 导航 | 转到定义、查找引用、按函数和结构体字段显示文档大纲 |

服务器支持多个未保存的缓冲区，按 UTF-16 位置接收整文档或增量修改。每次修改后重新分析当前文件。Z 目前按单文件编译，定义和引用仅在文件内查找，每次报告编译器遇到的第一个错误。语法不完整时，补全和导航会尽量使用已经识别出的声明。

## 跨平台编译

不指定目标时使用本机系统与架构。运行 `./z targets` 查看目标列表和当前宿主。`--target` 可放在源文件前后，接受下表的短名称、列表中的 LLVM 三元组或 `native`。

| 平台 | x86-64 | ARM64 | 链接工具链 |
| --- | --- | --- | --- |
| Linux GNU | `linux-x64` | `linux-arm64` | 目标架构的 GNU 工具链，例如 `aarch64-linux-gnu-gcc` |
| Windows GNU | `windows-x64` | `windows-arm64` | MinGW-w64 或 LLVM-MinGW，使用 Unicode 入口 `wmain` |
| macOS 11+ | `macos-x64` | `macos-arm64` | 本机 Xcode 工具链，或配置好 SDK 的 OSXCross |
| Android API 24 | `android-x64` | `android-arm64` | Android NDK。输出为命令行程序，不生成 APK |

```sh
./z targets
./z check examples/count_lf.z --target linux-arm64 --layout
./z emit-ir examples/hello.z --target macos-arm64 -o hello.ll
./z emit-obj examples/hello.z --target windows-x64
```

`emit-obj` 只需要支持目标架构的 Clang。得到的是未链接的程序目标文件，使用 Z 运行时符号。`build` 还需要目标平台的头文件、C 库和链接器。`run` 仅执行与当前宿主系统和架构一致的目标。

在本工作区可先执行 `. ./build/cross-env.sh` 启用本地缓存的 ARM64 工具链和 Android NDK。这个文件仅针对当前机器生成，其他机器按上表配置。以下命令从 Linux x86-64 构建四个版本。

```sh
./z build examples/count_lf.z --target linux-arm64
./z build examples/count_lf.z --target windows-x64
./z build examples/count_lf.z --target macos-arm64
./z build examples/count_lf.z --target android-arm64
```

跨平台产物默认写入 `build/<目标名>/`。例如 `build/windows-x64/count_lf.exe` 和 `build/macos-arm64/count_lf` 可以共存。本机产物仍在 `build/`。`-o` 可自定义输出路径，Windows 可执行文件名未指定扩展名时自动加 `.exe`。

### 选择工具链

- `Z_CLANG` 指定将 LLVM IR 编译为目标文件的 Clang。它必须支持所选架构。
- `--cc` 指定编译运行时和链接程序的 C 编译器路径，优先级高于 `Z_CC`。两者都接受单个可执行文件路径。需要附加参数时可以提供包装脚本。
- 未指定 C 编译器时，交叉编译会寻找 `./z targets` 中列出的工具。找不到时使用带目标参数的 Clang。`--sysroot` 可指定目标根目录。运行时会在编译阶段检查操作系统和架构，防止误用本机工具链。
- Android 优先使用 `ANDROID_NDK_HOME` 或 `ANDROID_NDK_ROOT` 指向的 NDK。也可以把 NDK 的工具目录加入 `PATH`。
- 交叉编译编译器和语言服务器可以运行 `make CC=x86_64-w64-mingw32-gcc Z=build/z.exe LSP=build/z-lsp.exe`。这里的 `CC` 决定工具自身运行的平台，`z build --target` 决定 Z 程序运行的平台。

```sh
./z build examples/hello.z --target aarch64-linux-gnu --cc aarch64-linux-gnu-gcc
./z build examples/hello.z --target windows-x64 --cc x86_64-w64-mingw32-gcc
```

八个目标均为小端 64 位平台，`usize` 和指针占 8 字节，结构体与资源登记项使用相同的对齐约定。编译器根据目标选择 LLVM 三元组和数据布局。Linux 和 Android 生成 ELF，macOS 生成 Mach-O，Windows 生成 COFF 目标文件和 PE 可执行文件。

## 验证固定内存预算

[count_lf.z](examples/count_lf.z) 逐块读取文件，统计字节 `0x0A` 的出现次数。`args.get(0)` 取得第一个用户参数。

```sh
./z check examples/count_lf.z --layout
./z build examples/count_lf.z
Z_STATS=1 Z_TEMP_INITIAL=0 Z_DYNAMIC_LIMIT=0 ./build/count_lf DESIGN.md
wc -l DESIGN.md
```

`check` 列出每个函数的帧大小以及从 `main` 开始的最大调用路径。加上 `--layout` 可以查看各变量相对帧起点的偏移量、大小和源码行号。`build` 默认生成 `build/<程序名>`，也可以用 `-o 路径` 指定输出。

| 当前计数程序的组成 | 字节 |
| --- | ---: |
| `main` 帧 | 16 |
| `count_lf` 帧，包含 4096 字节的数组 | 4192 |
| 运行时元数据 | 128 |
| 固定区合计 | **4336** |

帧按 16 字节对齐。调用时从预留区划出一帧，返回时回退分配位置，无需清空。循环每轮复用同一组槽位。编译器对每个函数保守地分配整个帧，计算峰值时只取直接被调函数中最大的调用路径。

`fixed` 是语言管理的固定区字节数。`startup` 包含固定区和临时区。Windows 还在启动映射内为用户参数的 UTF-8 副本、指针表和对齐预留空间。两者均按请求长度统计。进程还使用代码、只读常量、原生栈、系统库和内核资源，系统映射也有页对齐开销。

## 临时内存与系统分配

[read_chunk.z](examples/read_chunk.z) 打开一个文件，申请 4096 字节缓冲区，读取一次并返回实际读取字节的总和。用同一个程序验证三条分配路径。

```sh
./z build examples/read_chunk.z
Z_STATS=1 Z_TEMP_INITIAL=4KiB Z_DYNAMIC_LIMIT=0 ./build/read_chunk DESIGN.md
Z_STATS=1 Z_TEMP_INITIAL=0 Z_DYNAMIC_LIMIT=64KiB ./build/read_chunk DESIGN.md
Z_STATS=1 Z_TEMP_INITIAL=0 Z_DYNAMIC_LIMIT=0 ./build/read_chunk DESIGN.md
```

前两次输出相同的数字。第三次会报告 `OutOfMemory` 并以状态码 1 退出。三次的 `resources_live` 都应为 0。

| 环境变量 | 默认值 | 含义 |
| --- | --- | --- |
| `Z_TEMP_INITIAL` | `64KiB` | 启动时与固定区一起预留的临时区容量 |
| `Z_DYNAMIC_LIMIT` | `16MiB` | 同时存活的系统动态块上限，按页向上取整后计费 |
| `Z_STATS` | 关闭 | 设为 `1` 时向标准错误输出峰值和退出时仍在使用的空间、资源数 |

容量接受非负整数字节数或带 `KiB`、`MiB` 后缀的整数。当前实现用环境变量配置，无须改动程序或重新编译。

- `using b = try mem.temp(n)` 优先在临时区分配。剩余空间不足时整块向系统申请。
- `using b = try mem.alloc(n)` 直接向系统申请。Linux、macOS 和 Android 使用 `mmap` 与 `munmap`，Windows 使用 `VirtualAlloc` 与 `VirtualFree`。
- `mem.bytes(b)` 提供可写字节切片。新缓冲区初始内容为零，释放时不擦除原有数据。请求零字节返回 `InvalidSize`。
- `using f = try file.open(path)` 以只读方式打开文件。`try file.read(f, dst)` 返回实际写入目标切片的字节数，对非空缓冲区读取到文件末尾时返回 0。

## 类型、错误和资源

- 整数支持 `i8`、`i16`、`i32`、`i64`、对应的无符号类型和 `usize`。整数字面量默认使用 `i32`，有上下文时按目标类型检查。已定型的整数需要显式转换，例如 `u64(b)`。
- 支持 `bool`、只读 `str`、嵌套 `struct`、局部定长字节数组 `[N]u8`、只读 `[]u8` 和可写 `mut []u8`。`.len` 按字节计数，`buf[lo..hi]` 包含左端点，不包含右端点。
- `if` 和 `while` 的条件必须是 `bool`。`loop` 无条件循环。`for i in 0..n` 遍历半开区间，`for b in buf[..n]` 逐字节遍历切片。`break`、`continue` 只作用于最内层循环。
- `!T` 表示函数可能失败。`try` 传播错误，`fail BadInput` 返回自定义错误。进入每个 `using` 声明后，只有获取成功的资源才登记清理。块结束、提前返回、循环跳转和错误传播都会按相反次序清理离开的作用域。
- 句柄和视图可以通过 `let` 创建别名并传给其他函数，不能返回或存进结构体。可写切片的绑定本身不可重新赋值，允许修改它指向的数据。
- 未处理的资源错误使程序以状态码 1 退出。整数溢出、除零、越界和转换超出范围属于致命错误，状态码为 2，此时不保证逐项清理。

## 开发与验证

```sh
make test
make sanitize
make test-objects
make test-cross
./z emit-ir examples/count_lf.z -o build/count_lf.ll
opt -passes=verify -disable-output build/count_lf.ll
```

- `make test` 运行本机编译器测试和语言服务器测试，检查全部八个目标的参数、三元组和内存布局。有 `opt` 时还会校验 IR。
- `make test-lsp` 单独运行标准输入输出协议测试。测试客户端使用 Python 3 标准库，可通过 `PYTHON` 指定解释器路径。
- `make sanitize` 用 Clang 的 AddressSanitizer 和 UndefinedBehaviorSanitizer 重新编译前端和语言服务器并运行测试。
- `make test-objects` 需要包含相应后端的 Clang 和 `llvm-readobj`，检查目标文件格式和 CPU 架构。
- `make test-cross` 还需要全部目标的链接工具链及 `llvm-readelf`。它检查链接后的文件，不会执行异平台程序。

本次在 Linux x86-64 上验证了八个目标的编译和链接。运行测试覆盖本机、QEMU 下的 Linux ARM64 和 Wine 下的 Windows x64。macOS、Android 和 Windows ARM64 的运行行为尚未在目标系统验证。

| 源码 | 职责 |
| --- | --- |
| `src/main.c` | 命令行、工具链选择、编译和链接流程 |
| `src/target.c` | 目标名称、三元组和 LLVM 数据布局 |
| `src/host.c` | 宿主文件路径、临时目录和进程启动 |
| `src/lexer.c`、`src/parser.c` | 词法分析、语法树和结构体声明 |
| `src/types.c` | 内置类型、类型标识和数据布局 |
| `src/codegen/` | 类型检查、函数帧规划、资源清理路径和 LLVM IR 生成 |
| `src/support.c` | 编译期间的内存管理、字符串和错误提示 |
| `src/lsp/` | JSON-RPC、文档同步、诊断、符号索引和编辑器查询 |
| `runtime/z.c` | Z 程序运行时的内存、文件和资源管理 |

构建时会将 `runtime/z.c` 和 `src/codegen/prelude.ll` 嵌入 `z`，可以单独复制编译器到其他目录使用。`make clean` 仅清理编译器、语言服务器和构建辅助文件，保留已生成的 Z 程序。

当前仅支持单文件、单线程、同步运行，未绑定指定 CPU 核心。暂未实现浮点数、枚举、全局变量、通用数组、递归、函数指针、网络和设备接口。现阶段拒绝直接或间接递归，用于确保调用图存在静态内存上界。

为避免编译器调用栈溢出，解析时的语法嵌套深度和表达式树高度上限均为 512。函数调用图使用独立的栈遍历，不受这一上限影响。
