#!/bin/sh
# The regular suite needs only the frontend. Object and link tests are opt-in
# because a host's Clang may ship a subset of backends, SDKs and linkers.
set -eu
root=$(pwd)
case "$1" in /*) z=$1 ;; *) z=$root/$1 ;; esac
mode=$2
work=$(mktemp -d)
trap 'cd "$root"; find "$work" -depth -delete' EXIT
cd "$work"
source="$root/examples/count_lf.z"
fail() { printf 'FAILED: %s\n' "$*" >&2; exit 1; }
reject() {
    msg=$1
    shift
    if "$z" "$@" >out 2>err; then fail "expected failure: $*"; fi
    grep -Fq -- "$msg" err || { cat err >&2; fail "expected $msg"; }
}
inspect() {
    llvm-readobj --file-headers "$1" >headers
    grep -q "^Arch: $arch$" headers || fail "wrong architecture in $1"
    grep -q "^Format: $format" headers || fail "wrong format in $1"
}
"$z" targets >targets
native=$(awk '/\(native\)/ {print $1}' targets)
[ -n "$native" ] || fail 'missing native target'
"$z" emit-ir "$source" >native.ll
"$z" emit-ir --target native "$source" >auto.ll
cmp native.ll auto.ll
reject 'unsupported target' check "$source" --target not-a-target
reject 'unsupported target' emit-ir --target i686-pc-linux-gnu "$source"
reject 'duplicate --target' build --target linux-x64 --target linux-arm64 "$source"
reject 'missing value' build "$source" --target
reject 'apply only' check "$source" --sysroot /
reject 'unknown option' build "$source" --bad-option
cp "$source" protect.z
reject 'output would overwrite source' emit-obj protect.z -o protect.z
for target in linux-x64 linux-arm64 macos-x64 macos-arm64 windows-x64 windows-arm64 android-x64 android-arm64; do
    triple=$(awk -v t="$target" '$1==t {print $2}' targets)
    [ -n "$triple" ] || fail "$target not listed"
    case "$target" in
        *arm64) arch=aarch64 ;;
        *) arch=x86_64 ;;
    esac
    case "$target" in
        windows-*) format=COFF; ext=obj; exe=.exe ;;
        macos-*) format=Mach-O; ext=o; exe= ;;
        *) format=elf64; ext=o; exe= ;;
    esac
    "$z" check --layout "$source" --target="$target" >plan
    grep -Fq "Target: $target ($triple)" plan || fail "wrong target in $target report"
    grep -Fq "Fixed: 4336" plan || fail "unexpected fixed budget on $target"
    "$z" emit-ir --target "$target" "$source" -o target.ll
    grep -Fq "target triple = \"$triple\"" target.ll || fail "wrong triple for $target"
    grep -q '^target datalayout = "e-' target.ll || fail "missing layout for $target"
    "$z" emit-ir "$source" --target "$triple" >triple.ll
    cmp target.ll triple.ll
    if command -v opt >/dev/null; then opt -passes=verify -disable-output target.ll; fi
    dir=build
    if [ "$target" != "$native" ]; then
        reject 'cannot run' run --target "$target" "$source" -- --target native
        dir=build/$target
    fi
    if [ "$mode" != ir ]; then
        "$z" emit-obj "$source" --target "$target" >obj.log
        inspect "$dir/count_lf.$ext"
    fi
    if [ "$mode" = link ]; then
        "$z" build "$source" --target "$target" >link.log
        inspect "$dir/count_lf$exe"
        case "$target" in
            android-*) llvm-readelf -l "$dir/count_lf" | grep -q '/system/bin/linker64' ||
                       fail "missing Android interpreter" ;;
        esac
    fi
    printf 'ok %s (%s)\n' "$target" "$mode"
done
