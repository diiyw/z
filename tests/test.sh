#!/bin/sh
# Exercise the public CLI from an unrelated working directory.
set -eu
root=$(pwd)
case "$1" in /*) z=$1 ;; *) z=$root/$1 ;; esac
cases=$root/tests/cases
examples=$root/examples
work=$(mktemp -d)
trap 'cd "$root"; find "$work" -depth -delete' EXIT
cd "$work"
unset Z_TEMP_INITIAL Z_DYNAMIC_LIMIT Z_STATS
page=$(getconf PAGESIZE 2>/dev/null || getconf PAGE_SIZE 2>/dev/null || echo 4096)
host=$("$z" targets | awk '/\(native\)/ {print $1}')
passed=0
pass() { passed=$((passed+1)); printf 'ok %d - %s\n' "$passed" "$1"; }
fail() { printf 'FAILED: %s\n' "$*" >&2; cat err >&2; exit 1; }
contains() { grep -Fq -- "$2" "$1" || fail "expected '$2' in $1"; }
reject() {
    printf '%s\n' "$1" > bad.z
    code=0
    "$z" check bad.z >out 2>err || code=$?
    [ "$code" -eq 1 ] || fail "expected diagnostic for $1"
    contains err "$2"
    grep -Eq '^bad.z:[0-9]+:[0-9]+: error:' err || fail "missing diagnostic position"
}
native() { "$z" build "$1" -o test >plan; }
execute() {
    expected=$1
    temp=$2
    limit=$3
    shift 3
    code=0
    Z_STATS=1 Z_TEMP_INITIAL="$temp" Z_DYNAMIC_LIMIT="$limit" ./test "$@" >out 2>err || code=$?
    [ "$code" -eq "$expected" ] || fail "exit status $code, expected $expected"
    if [ "$expected" != 2 ]; then
        contains err 'frames_live=0 temp_live=0 dynamic_live=0 resources_live=0'
    fi
}
stdout_is() { printf '%s\n' "$@" >expected; cmp out expected || fail "wrong program output"; }

: >err
"$z" check "$cases/paths.z" >plan
contains plan 'Peak path: main -> scan -> nested'
contains plan 'Fixed: 240'
"$z" emit-ir "$cases/paths.z" >test.ll
if grep -q 'alloca ' test.ll; then fail 'found an alloca instead of a fixed slot'; fi
pass "peak path skips unreachable functions and reuses sibling frames"

reject 'fn main() { main() }' 'main -> main'
reject 'fn main() {} fn a() { b() } fn b() { a() }' 'a -> b -> a'
pass "direct and disconnected cyclic calls"

bad_stmt() { reject "fn main() { $1 }" "$2"; }
bad_stmt 'let a: i32 = 1; let b: i64 = 2; print(a+b)' 'expected i32, found i64'
bad_stmt 'let a: usize = 1; let b: u64 = a' 'expected u64, found usize'
bad_stmt 'let a: u8 = 256' 'out of range'
bad_stmt 'let a: i8 = -129' 'out of range'
bad_stmt 'let a = true; a = false' 'cannot reassign'
bad_stmt 'if 1 {}' 'expected bool'
bad_stmt 'break' 'enclosing loop'
bad_stmt 'let a = 1; let a = 2' 'duplicate'
bad_stmt '{ let x = 1 }; print(x)' 'unknown variable'
bad_stmt 'let b: [0]u8 = zero' 'invalid fixed array'
bad_stmt 'let b: [9223372036854775807]u8 = zero' 'address space'
bad_stmt 'try print(1)' 'fallible call'
bad_stmt 'let a = args.get(1)' "requires 'try'"
bad_stmt 'let a = try args.get(1)' 'returning !T'
reject 'fn main() {} fn f(x:bool) -> i32 { if x { return 1 } }' 'without returning'
pass "integer types, bindings, control flow and error propagation"

bad_fn() { reject "fn main() {} $1" "$2"; }
bad_fn 'fn g() -> []u8 { var buf: [1]u8 = zero; return buf[..] }' 'cannot return a scoped'
bad_fn 'fn g() -> !File { using f = try file.open("p"); return f }' 'cannot return a scoped'
bad_fn 'fn g() -> !void { let a = try mem.temp(8) }' "requires 'using'"
bad_fn 'fn g() -> !void { using b = try mem.temp(4); var v = mem.bytes(b) }' 'immutable'
bad_fn 'fn g(s: []u8) { s[0] = 1 }' 'read-only'
bad_fn 'fn g() { let bytes: [2]u8 = zero; let p: mut []u8 = bytes[..] }' 'expected mut'
pass "no escape of handles or slices, no writes to immutable data"

reject 'fn main() {
    let a = @
}' 'bad.z:2:13:'
reject 'fn main() {' 'unterminated block'
reject 'fn main() { print("oops) }' 'unterminated string'
reject 'fn main() { print(0x0xFF) }' 'integer literal'
deep=$(awk 'BEGIN { for(i=0;i<600;i++) printf "!" }')
reject "fn main() { print(${deep}true) }" 'syntax nesting too deep'
chain=$(awk 'BEGIN { for(i=0;i<600;i++) printf "1+" }')
reject "fn main() { print(${chain}1) }" 'expression nesting too deep'
pass "source positions and malformed input"

reject 'struct S { f: File } fn main() {}' 'fields must be scalar'
reject 'struct S { s: []u8 } fn main() {}' 'fields must be scalar'
reject 'struct S { s: S } fn main() {}' 'unknown type'
bad_record() { reject "struct P {x:i32, y:i32} fn main() { $1 }" "$2"; }
bad_record 'let p = P { x: 1 }' "missing field 'y'"
bad_record 'let p = P { x: 1, x: 2 }' 'duplicate field'
bad_record 'let p = P { x: true, y: 1 }' 'expected i32'
bad_record 'let p: P = zero; p.y = 2' 'cannot reassign'
bad_record 'let p: P = zero; print(p.z)' "unknown field 'z'"
bad_record 'let p: P = 1' 'expected P, found i32'
pass "record field types and complete initialization"

echo 'fn main() -> !void { var a: [3]u8 = zero; using b = try mem.temp(32); let v = mem.bytes(b) }' >layout.z
"$z" check layout.z --layout >plan
tr -s ' ' <plan >layout
contains layout 'Fixed: 192'
contains layout '+0 3 a: [3]u8'
contains layout '+8 32 b: mem.temp resource'
contains layout '+40 8 b: Buffer'
contains layout '+48 16 v: mut []u8'
pass "alignment, padding and resource slots"

native "$examples/count_lf.z"
contains plan 'Fixed: 4336'
awk 'BEGIN { printf "%4095s\n\n","x"; for (i=0;i<65536;i++) print "0123456789012345678901234567890"; printf "!" }' >big
execute 0 0 0 big
stdout_is 65538
contains err 'fixed=4336'
contains err 'frames_peak=4208 temp_peak=0 dynamic_peak=0'
case "$host" in windows-*) ;; *) contains err 'startup=4336' ;; esac
: > empty
execute 0 0 0 empty
stdout_is 0
execute 1 0 0
contains err MissingArgument
execute 1 0 0 missing
contains err FileNotFound
execute 1 0 0 .
case "$host" in windows-*) contains err OpenFailed ;; *) contains err ReadFailed ;; esac
pass "streaming and I/O errors with both buffer pools disabled"

native "$examples/read_chunk.z"
printf '\001\002\003\377' >input
execute 0 4KiB 0 input
stdout_is 261
contains err 'temp_peak=4096 dynamic_peak=0'
execute 0 4095 "$page" input
stdout_is 261
contains err "temp_peak=0 dynamic_peak=$page"
execute 1 4095 4095 input
contains err OutOfMemory
if Z_TEMP_INITIAL=-1 ./test >out 2>err; then fail 'accepted a negative capacity'; fi
contains err 'invalid Z_TEMP_INITIAL'
pass "exact fit, fallback and allocation failure after opening a file"

native "$cases/release.z"
execute 0 4 "$page"
stdout_is 25
contains err "temp_peak=4 dynamic_peak=$page"
pass "break and continue release only the current iteration"

native "$cases/fail.z"
execute 1 28 "$page"
[ ! -s out ] || fail 'failed expression printed a result'
contains err BadInput
contains err "temp_peak=28 dynamic_peak=$page"
pass "explicit failure unwinds all callers"

native "$cases/arithmetic.z"
execute 0 0 0
stdout_is ABCD -252 true true 4 18446744073709551615
pass "arithmetic, short circuits and mutable slices"

native "$cases/traps.z"
panic() { execute 2 0 0 "$1"; contains err 'at line'; contains err "$2"; }
panic a 'index out of bounds'
panic aa 'slice out of bounds'
panic aaa 'integer overflow'
panic aaaa 'integer overflow'
panic aaaaa 'conversion out of range'
panic aaaaaa 'division by zero'
pass "traps include a line number and reason"

native "$cases/records.z"
contains plan 'Fixed: 224'
execute 0 0 0
stdout_is -4 -3 1 3 6
pass "record copies and nested alignment"

native "$cases/oversize.z"
execute 1 8 "$page"
stdout_is 4096 4096 4096 4096
contains err OutOfMemory
pass "capacity reuse and overflow of dynamic size"

"$z" run "$examples/hello.z" >out
stdout_is '你好，Z' 0 '你好，Z' 1 '你好，Z' 4
cp "$examples/point.z" 'input file.z'
"$z" build 'input file.z' >plan
'./build/input file' >out
stdout_is 10 13 21
"$z" run "$examples/count_lf.z" -- 'input file.z' >out
stdout_is "$(wc -l <'input file.z' | tr -d ' ')"
ln 'input file.z' alias.z
if "$z" emit-ir 'input file.z' -o alias.z >out 2>err; then fail 'overwrote source'; fi
contains err 'output would overwrite source'
pass "relocatable compiler, CLI arguments, output paths and source protection"

for f in "$examples"/*.z "$cases"/*.z; do
    "$z" emit-ir "$f" -o test.ll
    if command -v opt >/dev/null; then opt -passes=verify -disable-output test.ll; fi
done
pass "LLVM IR generation for all fixtures"
printf '%d test groups passed\n' "$passed"
