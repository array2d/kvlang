<div align="center">

<img src="docs/kvlang-mark.svg" width="104" alt="kvlang logo">

# kvlang

**Interpreted in KVSpace and compiled for native execution**<br>
`rwfunc` → `rwkernel` → instruction set architecture (ISA)

[![CI](https://github.com/array2d/kvlang/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/kvlang/actions/workflows/ci.yml) [![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE) [![Tutorial Examples](https://img.shields.io/badge/tutorials-236%20examples-4c1)](tutorial/) [![Spec](https://img.shields.io/badge/spec-84%20chapters-blueviolet)](stdlib/kvlang/spec/)

**English** · [简体中文](README_CN.md)

</div>

kvlang addresses code and data in one KVSpace tree. `runtimec3` interprets each `rwfunc` and calls `launchrwkernel` when it reaches a kernel call. Each compiled `rwkernel` carries an `arch` attribute identifying the processor architecture that can execute its machine code.

> [!IMPORTANT]
> **The specification is the single source of truth.** Language facts live in [`stdlib/kvlang/spec/`](stdlib/kvlang/spec/) — 84 chapters of normative text plus the authoritative grammar, written in kvlang itself and laid out into `/lib/kvlang/spec/…`. Any change to language behavior is spec-driven: edit the spec clause and its anchored example first, then the implementation, until the anchored tutorials pass on every backend. When spec and implementation disagree, the spec wins and the implementation is the defect. This README is a teaching derivative.

## Contents

- [Execution architecture](#execution-architecture)
- [From score to _score](#from-score-to-_score)
- [Use cases](#use-cases)

- [Repository Layout](#repository-layout)
- [Getting Started](#getting-started) — [Install](#install) · [Quick Start](#quick-start-from-source) · [Single-file binary](#single-file-binary-linux)
- [Language Guide](#language-guide) — [Ten Rules](#ten-rules-read-this-first) · [Program Structure](#program-structure) · [Write Forms](#write-forms--and--) · [Types](#types) · [langtype](#langtype-two-forms) · [Arrays](#arrays-compact-) · [Maps and struct](#maps-member-access-and-struct) · [Pointers](#pointers) · [Control Flow](#control-flow-inside-rwfunc-bodies-only) · [Operators](#operators) · [Builtins](#builtins) · [Worked Example](#worked-example)
- [Tutorial](#tutorial)
- [Benchmark](#benchmark)
- [Specification](#specification)
- [License](#license)

## Execution architecture

[Proposal #676](https://github.com/array2d/kvlang/issues/676) separates what a function reads and writes, how much work a kernel performs in one call, and which instructions the processor executes. Several functions can fuse into one kernel, or one function can split into several kernels, while the caller keeps the same read/write interface.

![runtimec3 interprets rwfunc in KVSpace. v9 produces an architecture-specific rwkernel. runtimec3 dispatches it through launchrwkernel to a matching CPU or, as planned, GPU.](docs/kvlang-architecture.en.png)

1. **rwfunc · KVSpace addressing** [`layout`](layout/) places source definitions in `/lib` at O0, preserving parameter types, instructions and calls. In [`runtimec3`](runtimec3/src/rwfunc.c), `interpretrwfunc` reads the definition from KVSpace one instruction at a time. A function call creates a frame. A kernel call goes to `launchrwkernel`.
2. **rwkernel · OS process memory** [`v9`](v9/) reads the same definitions and fuses eligible operations. KVSpace stores the resulting machine code in the artifact body, with `arch`, argument counts and source timestamps in its attributes. [`runtimec3`](runtimec3/src/rwkernel.c) validates the native artifact, copies its code into private process memory and marks the pages read-only and executable. The entry address belongs to that process alone.
3. **ISA · Machine instructions** The same logical kernel can have separate builds for different CPU and GPU architectures. In the proposed design, `runtimec3` uses `launchrwkernel` to dispatch a call to a target matching the artifact’s `arch`. A CPU runs a native entry in the process. A GPU executes device instructions after the host launches the kernel through the device interface.

**Current support.** Each artifact key holds one native build. The loader supports `aarch64` and `x86_64` and rejects a mismatched host architecture. `v9 emit "$store" /lib/score cuda` emits CUDA source for supported functions. Storing multiple builds per kernel, selecting a target automatically and launching on a GPU are planned. The diagram shows `sm_80` and `sm_90` as example targets.

## From score to _score

`score(3, 4, 5)` calls `affine` to get 17, then squares it to produce **289**.

```kv
rwfunc affine(int64 #value, int64 #scale, int64 #bias) -> (*int64 #result) {
    _add(_mul(value, scale), bias) -> *result
}

rwfunc score(int64 #value, int64 #scale, int64 #bias) -> (*int64 #result) {
    affine(value, scale, bias) -> shifted:int64
    _mul(shifted, shifted) -> *result
}
```

Interpreting `score` calls `_mul → _add → _mul`. During compilation, `v9` inlines `affine` and uses LLVM and Clang to produce `_score`. Calling `_score` takes one kernel launch. In the AArch64 example, `madd` computes the multiply-add and `mul` squares the result.

```text
/lib/score/.param/[0,-1]    int64
/lib/score/.text/[1,0]      rwfunc    affine
/lib/score/.text/[2,0]      rwkernel  _mul
/rwkernel/llvm/_score       [N]uint8
```

The last row holds N bytes of machine code. The original function remains at `/lib/score`. The loader and dispatcher check source timestamps for both `score` and `affine` to prevent stale code from running. See [compilation, loading and batched calls](v9/docs/runtime-data.md).

## Use cases

- **deepx** describes model structure and operator dependencies in kvlang so a compiler can choose fusion boundaries for each target.
- **byteseek** uses KVSpace paths to access definitions and data, letting an agent inspect and edit the computations it runs.

## Repository Layout

```
kvlang/
├── runtimec3/            C11 interpreter and rwkernel loader for #676
├── v9/                   rwfunc fusion and LLVM code generation
├── layout/               layout, the O0 compiler (Rust)
├── byteseek/             byteseek, the reference host and CLI (Rust)
├── stdlib/               standard library; stdlib/kvlang/spec/ is the specification
├── tutorial/             examples, which double as the conformance suite
├── error_cases/          expected-diagnostic cases
├── benchmark/            cross-language, cross-backend benchmarks
├── extruntime_tutorial/  example extension runtimes: json (Go), numpy (Python)
├── extensions/kvlang/    VS Code language support for .kv files
├── site/                 source of kvlang.com
├── oldhero/              archived oldgo/, runtime/, runtimec/ (#639), runtimec2/
├── docs/                 logo and architecture figures
├── article/              design essays
└── ci/  tools/           dependency fetch and single-binary staging scripts
```

## Getting Started

### Install

```bash
curl -fsSL https://raw.githubusercontent.com/array2d/kvlang/master/install.sh | sh
```

Detects OS/arch and fetches the **latest** release — `linux-x86_64` or `darwin-arm64`. Each tarball is self-contained (kvlang runtime + layout, the kvspace dispatch front end, both backends, and every header), and installs to `/usr` on Linux, `/usr/local` on macOS (`/usr` is SIP-protected there).

```bash
PREFIX=/opt/kvlang VERSION=v0.2.18 sh install.sh   # override prefix / pin a version
```

It installs `byteseek` (runtime CLI), `kvlanglayout` (layout CLI) and `kvspace` (backend CLI) into `<prefix>/bin`, the libraries into `<prefix>/lib` + `<prefix>/lib/kvspace`, and the headers into `<prefix>/include/{kvlang,kvspace,…}`.

### Quick Start (from source)

From the #676 checkout, set `KVSPACE_SRC` to the local KVSpace source directory. Install a C toolchain, CMake, Rust and Clang.

```bash
make layout runtimec3 KVSPACE_SRC="$KVSPACE_SRC"
cargo build --manifest-path v9/Cargo.toml
```

The commands below are for releases that include `byteseek`. The default build on this branch includes only `layout` and `runtimec3`.

```bash
./bin/byteseek tutorial/runtimec/01-basics/hello.kv   # run a file (entry rwfunc test)
./bin/byteseek -c 'println("hello, world")'  # inline mode (entry init)
./bin/byteseek vet my.kv                     # parse + lower only
./bin/byteseek format my.kv                  # format to stdout
./bin/byteseek layout my.kv                  # print the entry point
./bin/byteseek printlib my.kv                # reconstruct /lib as runnable kvlang (layout result, no .src)
```

`make` targets: `all` · `runtimec3` · `layout` · `byteseek` · `json` · `oldhero` · `test` · `install` · `clean`. `make install` places the libraries in `/usr/lib`, the CLIs (`byteseek`, `kvlanglayout`) in `/usr/bin`, and headers in `/usr/include/kvlang`.

**Sibling repositories are not defaults.** Targets that touch the kvspace source repo (`kvspace-libs`, `kvspace-frontend`, `kvspace-cli`, `kvspace-durable-lib`, `kvlang-xvalue`, `runtimec3`, `check-kvspace-head`) **require explicit paths** and stop with `$(error)` plus a copy-pasteable command when one is missing:

```bash
make kvspace-libs KVSPACE_SRC=/path/to/kvspace KVSPACE_DUR_SRC=/path/to/kvspace-durable
cmake -S xvalue -B build/kvlang-xvalue \
  -DKVLANG_KVSPACE_INCLUDE_DIRECTORY=/path/to/kvspace/include \
  -DKVLANG_KVSPACE_LIB_DIRECTORY=/path/to/kvspace/build
```

Rationale: a sibling layout is a local accident, not a contract. It has already caused three classes of incident — the build silently picking up a non-pinned version from the sibling checkout, CI cloning repos into a fixed adjacent directory it then dare not restructure, and pod rebuilds invalidating every path while the error points at the wrong cause. **Once a default exists, the correct path becomes "the one not shadowed by the default", and nobody ever verifies it.**

**Backend** is chosen at link time, not by DSN. The `KVSPACE` DSN names a store; `libkvspace` accepts only `shm://` and returns NULL for any other scheme (no runtime dispatch, no `dlopen`).

```bash
KVSPACE=shm:///tmp/kvlang.shm ./bin/byteseek tutorial/runtimec/01-basics/hello.kv   # libkvspace
# fs:// and redis:// require linking kvspace-durable instead of libkvspace.
```

Two more modes: `byteseek create <func>` prints a vthread `vid`, and `byteseek run <vid>` resumes from the persisted PC (crash recovery). With `--lib p1:p2:…` (instead of an entry), byteseek lays out every `.kv` under those paths and runs each lib's `init`; there is no environment variable for this.

### Single-file binary (Linux)

`make single` builds `bin/kvlang-single`: one executable with every project-owned
shared library embedded as bytes. At startup they are written to anonymous
`memfd_create` objects and loaded with `dlopen("/proc/self/fd/N")` — nothing is
extracted to disk, and the binary needs no `LD_LIBRARY_PATH`, rpath, or installed
kvspace/kvlang libraries (`ldd` shows only libc/libm/libgcc).

```bash
./ci/deps.sh          # or point KVSPACE_DEPS_DIR at an existing deps prefix
make single           # → bin/kvlang-single
ldd bin/kvlang-single # only system libraries
KVSPACE=shm:///tmp/s.db bin/kvlang-single -c 'print("ok")'
```

The self-contained tarball remains the supported/released artifact; the
single-file binary is an additional Linux artifact (macOS is a follow-up).

<details>
<summary>How the loader works, and running the tutorial suite on the single binary</summary>

`KVSPACE` (the DSN) selects the backend, and the loader itself sets no environment
variables. The loader maps the backends from memory; the dispatch front end reuses
them by SONAME with
`dlopen(name, RTLD_NOW | RTLD_NOLOAD)`, so no backend directory, rpath, or
`LD_LIBRARY_PATH` is involved. The front end embedded in the payload must carry
that NOLOAD support — build it from current kvspace sources and pass
`FRONTEND_SO=<path> make single` (the build fails loudly otherwise). To run the
tutorial suite against the single binary, point the layout step at its own
`layout` subcommand and put a `kvlang` symlink on `PATH` for the nested-exec test
case:

```bash
printf '#!/bin/sh\nexec env KVSPACE="$2" "$PWD/bin/kvlang-single" layout "$1"\n' > /tmp/kl.sh
chmod +x /tmp/kl.sh && ln -sf "$PWD/bin/kvlang-single" /tmp/kvlang
PATH=/tmp:$PATH KVLANG_TERM_BIN="$PWD/bin/kvlang-single" KVLANG_LAYOUT_BIN=/tmp/kl.sh \
  KVSPACE=shm:///tmp/tut python3 tutorial/test.py --no-build
```

</details>

## Language Guide

### Function signatures and in-place updates

A named parameter starts with its type, followed by `#name`. The body uses the name without `#`. Each key appears on only one side of the signature. Read parameters go on the left of `->`. Outputs and in-place updates go on the right.

```kv
lib main {
    rwfunc add(int64 #a, int64 #b) -> (*int64 #c) {
        a + b -> *c
    }

    rwfunc add_to(int64 #delta) -> (inplace *int64 #total) {
        *total + delta -> *total
    }
}
```

- **Write only.** `add` reads `a` and `b` and writes the sum through `*c`. The caller can supply a fresh output slot.
- **Read and update.** `add_to` declares `total` once, as `inplace *int64 #total`. The keyword goes before the type. The instruction `*total + delta -> *total` reads the old value and writes back the new one.

```kv
rwfunc test() -> () {
    main/add(7, 3) -> total:int64
    main/add_to(5) -> total
}
```

The first call initializes the local slot `total:int64` to 10. The second updates it to 15. The `name:type` syntax declares a local slot. A function signature uses `type #name`.

### Ten Rules (read this first)

1. Multiplication is `×`, division is `÷`. `*` is not multiply (it is the pointer / dereference operator). `/` is not divide (it is the path separator and comment marker).
2. There is no `int` / `float` / `char` shorthand and no `object`. Numbers are exact-width (`int64`, `float64`, …); a string is `[]char/<encoding>`; heterogeneous records are `{k=v}` literals or `struct`.
3. Assignment goes both ways: `expr -> slot` (write slot on the right) and `slot = expr` (write slot on the left). `=` is not an expression — equality is `==`. There is no `<-`.
4. One instruction per line, clearest; `;` is equivalent to a newline (`a = 1; b = 2` is legal).
5. Use `//` for line comments and `/* */` for nested block comments. In signatures, `#name` labels a parameter after its type.
6. Strings are only `"…"` (escaped) or `r"…"` / `r#"…"#` (raw). No `"""` triple quotes, no backticks.
7. Read parameters are read-only. Ordinary write parameters are write-only. To update an existing value, initialize it at the call site and declare it once on the write side as `inplace *int64 #total`.
8. Arrays carry a `[]` prefix: `a:[]int64 = [1, 2, 3]`. Empty containers must be typed: `d:'[]char/utf32'int64 = {}`.
9. `+` only joins like with like: char+char concatenates, number+number adds; `"label" + n` is a TypeError. For labeled output use multiple arguments: `println("answer =", n)` (space-separated).
10. Functions pass results through write parameters. For `rwfunc f(int64 #x) -> (*int64 #result) { x + 1 -> *result }`, the call `f(3) -> y:int64` writes 4 into `y`.

### Program Structure

A file is a sequence of `lib` blocks, `rwfunc` declarations, and instructions. There is **no `import`** — the `/lib` tree itself is the global namespace, and a cross-lib call is written with the full path or the qualified name `pkg/func`. Every parameter must carry a type annotation.

```kv
rwfunc test() -> () {
    total = 0
    1 -> i
    while (i <= 5) {
        total + i -> total
        i + 1 -> i
    }
    println(total)          // 15
}

test()
```

The entry point is conventionally `rwfunc test()` for a file and `init` for inline source; bare instructions at lib level are combined into the implicit `init`. `if` / `while` / `for` may appear only inside an `rwfunc` body.

### Write Forms (`=` and `->`)

```kv
x = 40 + 2                  // = : write slot on the left
x × y -> z                  // -> : write slot on the right
f(a, b) -> r                // write-param mapping for calls; multiple: -> x, y; discard: -> _
```

`=` is only a source-level alias for "write left"; what lands in kvspace is always the `->` axis structure, with read params on the negative axis and write params on the positive axis. A write slot must be a **location**: a bare name (frame-local), `/abs/path` (global key), or `base/member`. Literals are not locations.

**Read parameters stay read-only** through aliases, members and indices. To update an array or map in place, put it only on the write side and prefix its type with `inplace`. The update must read and write the same slot in one instruction, either directly or through an `inplace` call.

### Types

Exact-width numbers: `int8 int16 int32 int64 uint8 uint16 uint32 uint64 float32 float64`. Low-precision kinds for tensor annotation (the runtime moves bytes, it does not arithmetic them): `float16` `bfloat16` `float8/e4m3` `float8/e5m2`. Others: `bool`, `char/utf8` `char/utf32` `char/ascii`, `stringkeymap`, `index`, `struct`, `time`, `duration`, `any`.

```kv
float64(3) -> f          // 3.0
int64(3.9) -> i          // 3 (truncates toward zero)
int64("42") -> n         // 42
bool(1) -> b             // true
char/utf32(x) -> s       // string encoding conversion (e.g. char/utf8 → char/utf32)
```

The ten numeric operators are both constructors and converters. Arithmetic keeps width (same-width ops stay same-width and wrap on overflow); mixed widths promote to the wider (`int32 + int64 → int64`), and any float promotes to float. `index` and `extindex` are **storetypes**, not kinds; `p` (ptr) and `None` are not kinds either.

`string/formatint(n, base)` / `string/formatuint(n, base)` render integers in a base; `string/parseint(s, base)` / `string/parseuint(s, base)` parse them (base 2..36).

### langtype: two forms

A **langtype** is a value's real type: one concrete kind plus determinate `[dims]`, with no unions and no axis quantifiers. A **def langtype** is the matching type at a definition site (a `def rwkernel` signature row, or an `rwfunc` param definition) and may contain unions `A|B`, the axis quantifiers `.` `?` `*` `+`, `any`, and mapexpr — one def langtype can match many langtypes. Both roles share one grammar (the appendix grammar is authoritative), and both are called a **kindexpr** when the emphasis is on "one concrete type-expression string".

### Arrays (compact `[…]`)

```kv
a:[]int64 = [7, 2, 9, 4]
ndarray/numel(a) -> n     // 4 (element count)
ndarray/dim(a) -> d       // 1 (rank)
ndarray/shape(a) -> sh    // per-axis lengths
xv/at(a, 2) -> e          // 9 (out of range errors)
xv/set(a, 1, 99) -> b     // new array [7, 99, 9, 4]
a[0] -> head              // 7
xv/langtype(a) -> lt      // "[4]int64"
xv/bodylen(a) -> bl       // 32 (body bytes)
```

An array has two physical forms, and **the literal brackets determine which**: `[1,2,3]` is **compact** (fixed-length, same-type elements packed contiguously in one XValue; `[N]T` / `[d0,d1]T`), while `{v0,v1,…}` is **stringkeymap** form (each element an independent child key, growable; variable-length strings live here, not in `[…]`). Multi-dimensional `[2,3]int64` is a compact ndarray. Fixed-length initialization is written `a:[1024]int32 = []` (all zero). Conversions are `array/scatter` (compact → stringkeymap) and `array/compact` (reverse).

Traverse a compact array with `while` + `ndarray/numel` + `xv/at`. A string array or a variable-length collection uses the `{}` form.

### Maps, Member Access, and struct

Container members are accessed with `/` (U+002F) — **never** `[]`, which indexes only compact arrays. The access key is, verbatim, the key formatter's output; kvspace and the runtime must not rewrite, normalize, or auto-wrap it. A bare-scalar key and a 1-tuple key are different formatters and never interconvert: `b:'int64'int64 = {}` is reached as `b/200`, not `b/[200]`. An array shape (`[N]T`) may not be a key at all.

```kv
d:'[]char/utf32'int64 = {}     // empty stringkeymap must be typed
d/a = 10                      // static member write
d/a -> x
k = "a"
d/{k} -> v                     // dynamic member read: k's value becomes the key
k = "c"
30 -> d/{k}                   // dynamic member write

m = map()                     // stringkeymap constructed empty

r = {name="kv", ver=1}        // struct literal (heterogeneous record; there is no object)
r/name -> n                   // member read
5 -> r/ver                    // struct members are writable
```

A map's declaration form is `memheadname : memitemkey_formatter · memitemvalue = {}` — the key side is a **formatter** (a key lives only in the path system, never in an XValue body), choosing among a bare scalar, a string key `[]char/<encoding>`, or a scalar tuple `[scalar,…]`. The value side recurses, so maps nest.

Named struct (for field defaults or a reusable type):

```kv
struct Point { x:int64=0 y:int64=0 }
rwfunc test() -> () {
    p:Point = {x=3 y=4}
    println(p/x, p/y)         // 3 4
}
```

`struct Name { field:type=default }` registers a prototype at `/lib/Name`; instantiating `Name{f=v}` clones the prototype, overrides the given fields, and type-checks them. A struct is not a parallel type registry — the prototype is itself KV data.

Data shared across functions lives at **absolute paths** (frame-locals die when the frame returns): `/n1/val = 1`.

### Pointers

`&x` is the **absolute-address** operator (`&x ≡ kvlang/abs(x)`): it yields a pointer, a `ref=1` value whose head storetype/langtype describe the target's full form and whose body is the target key path. `*p` dereferences; `(*p)/field` accesses a member of the target. Assignment checks the pointer's declared target langtype against the pointed-to key's actual langtype for **one hop only**. Value containers (a map langtype or a struct prototype path) have no body to copy and must be passed as `*T`. **An empty pointer is `None`** — there is no `""` sentinel, and `p == ""` is illegal; test `p != None`. A plain string variable is not a pointer.

`base/k` selects the literal key `k`. `base/{k}` uses the value of `k`. Dereference a pointer before selecting a member, as in `(*p)/{k}`.

### Control Flow (inside rwfunc bodies only)

```kv
if (c) { … } else if (c2) { … } else { … }
while (c) { … }
for (e in arr) { … }        // iterates a compact array
break / continue
return                      // no return value
```

Map traversal uses `while` + `kvspace/listlen` + `kvspace/listat` (`for`-`in` is not reliable on maps) — note the directory path needs a trailing `/`. Control flow is source syntax only; layout flattens it into a linear irseq and lowers it to `goto` / `br`.

### Operators

| Category | Symbols |
|------|------|
| Arithmetic | `+` `-` `×` `÷` `%` |
| Unary prefix | `-` `!` `√` (sqrt) `&` (absolute address) `*` (dereference) |
| Comparison | `==` `!=` `<` `>` `<=` `>=` (and `≠` `≤` `≥`) |
| Logic / bitwise | `&&` `\|\|` `!` and `&` `\|` `^` `<<` `>>` |

> `÷`: both operands integers → integer division (`7÷2`=3); either side float → float division (`7.0÷2`=3.5).
> `/` is reserved for paths and comments; `*` is the pointer/dereference operator, not multiplication.

### Builtins

`runtimec3` provides integer arithmetic, comparison, logical, bitwise and copy kernels. The interpreter handles `_goto`, `_branch` and `_return` for conditionals, `while` loops and recursive calls. The list below covers the wider language and extension interfaces. Availability varies by release.

**Math / compare / logic / bit:** `add`(`+`) `sub`(`-`) `mul`(`×`) `div`(`÷`) `mod`(`%`) `pow` `sqrt`(`√`) `exp` `log` `neg` `abs` `sign` `min` `max`; `eq` `neq` `lt` `gt` `le` `ge` `and` `or` `not` `bitand` `bitor` `bitxor` `shl` `shr`
**Type constructors:** `bool` `int8` … `int64` `uint8` … `uint64` `float32` `float64` `char/utf32` `char/utf8` `char/ascii`; container constructors `map` `array` `struct/new`
**`array/`:** `scatter` `compact` `append` `slice` `fill`  ·  **`ndarray/`:** `numel` `dim` `shape`
**`xv/`:** `at` `set` `reshape` `reinterpret` `langtype` `bodylen`
**`string/`:** `len` `char` `ord` `cmp` `find` `slice` `concat` `set` `formatint` `formatuint` `parseint` `parseuint`
**`kvspace/`:** `get` `set` `del` `deltree` `cp` `cpdir` `cplist` `list` `listlen` `listn` `mkindex` `extindex` `rmindexext` `watch`
**`time/` / `time/duration/` / `random/`:** `now` `sub` `add` `before` `after`; `nanos` `millis` `seconds` `minutes` `hours` and the `as_*` forms; `uint64` `int63` `intn`
**`vthread/` / debug:** `create` `run` `call` `sleep` `setstatus`; `debugger` (≡ `vthread/setstatus("paused")`)

`runtimec3` accesses only KVSpace. A host or extension supplies terminal operations.

```kv
print(x,…)              // no spaces, no newline
println(x,…)            // space-separated, newline
cerr(x,…)               // like println, to stderr
printf(fmt,…)           // C-style: %d %i %u %o %x %X %f %e %g %c %s %%; no newline
input(prompt) -> line   // read one line of stdin
```

String↔bytes goes through `xv/reinterpret`. A small kvlang-level stdlib wraps common patterns as rwfuncs: the [`stdlib/`](stdlib/) libs `kvspace` (`has`, `get_or`, `set_default`), `string`, `math`, `time`, `time/duration`, `xv`, `http`.

### Worked Example

```kv
rwfunc test() -> () {
    s = "hello"
    string/len(s) -> n
    println(n)                  // 5

    a:[]int64 = [1,2,3,4]
    0 -> acc
    0 -> i
    while (i < ndarray/numel(a)) {
        xv/at(a, i) -> e
        acc + e -> acc
        i + 1 -> i
    }
    println(acc)                // 10

    d:'[]char/utf32'int64 = {}
    d/a = 10
    d/a -> x
    println(x)                  // 10
}
```

For an LLM-oriented one-page summary of the language, see [`stdlib/kvlang/kvlangbrief.kv`](stdlib/kvlang/kvlangbrief.kv).

## Tutorial

236 self-contained examples (`// 期望输出` headers give expected output for 228 of them), organized by topic:

| Directory | Topics | Examples |
|---|---|--:|
| [`01-basics/`](tutorial/runtimec/01-basics/) | hello, arith, precision, numtypes, strings, … | 18 |
| [`02-func/`](tutorial/runtimec/02-func/) | rwfunc, call, accumulator | 4 |
| [`03-control/`](tutorial/runtimec/03-control/) | if, while, for, guess | 5 |
| [`04-ndarray/`](tutorial/runtimec/04-ndarray/) | compact arrays, subscript, multi-dim | 12 |
| [`05-dict/`](tutorial/runtimec/05-dict/) | maps, dynamic keys, missing-key → None | 3 |
| [`06-algo/`](tutorial/runtimec/06-algo/) | gcd, collatz, power, factorial, … | 8 |
| [`07-lib/`](tutorial/runtimec/07-lib/) | lib blocks, nested, cross-lib, anonymous | 13 |
| [`08-leetcode/`](tutorial/runtimec/08-leetcode/) | LeetCode solutions | 88 |
| [`09-debugger/`](tutorial/runtimec/09-debugger/) | debugger builtin | 3 |
| [`10-types/`](tutorial/runtimec/10-types/) | typed maps, nested types, tuple keys | 8 |
| [`11-string/`](tutorial/runtimec/11-string/) | string operations | 9 |
| [`12-struct/`](tutorial/runtimec/12-struct/) | struct declaration, fields, pointers, lists | 10 |
| [`13-stdlib/`](tutorial/runtimec/13-stdlib/) | stdlib libs: time, duration, kv, xv, math, string | 15 |
| [`14-networld/`](tutorial/byteseek/14-networld/) | process exec, filesystem, http | 10 |
| [`15-vthread/`](tutorial/runtimec/15-vthread/) | vthread create/call/run | 4 |


```bash
./bin/byteseek tutorial/runtimec/01-basics/hello.kv        # run one example
./bin/byteseek tutorial/runtimec/06-algo/gcd.kv            # gcd = 6

python3 tutorial/test.py                          # whole suite — the conformance test
python3 error_cases/error_test.py                 # expected-diagnostic cases
```

`tutorial/test.py` discovers every `.kv` under `tutorial/`, extracts the `// 期望输出` expectations, lays the file out with `bin/kvlanglayout` and runs it, then matches stdout. The tutorial suite **is** the conformance test: an implementation conforms when, for each anchored example, the output is byte-identical on every backend. `error_cases/` holds 37 cases across 10 diagnostic categories.

## Benchmark

`benchmark/` is a cross-language, cross-backend performance harness. Each case is one algorithm implemented identically in kvlang / Python / Rust / C; kvlang runs on all three kvspace backends (`shm` / `fs` / `redis`) as separate columns, with the native/scripting versions as baselines. Scales are fixed for long-term comparability, and every run appends to a versioned CSV — same host + case, sorted by version, gives the perf-evolution curve.

Ten cases: `binary_search`, `binary_trees`, `fib`, `hash_table`, `iops`, `k_nucleotide`, `matmul`, `nqueens`, `prime_sieve`, `quicksort`.

```bash
python3 benchmark/run.py            # all cases × three backends, appends a versioned CSV
python3 benchmark/run.py --show     # print recorded history
```

See [benchmark/README.md](benchmark/README.md) for cases, timing convention, and CSV schema.

## Specification

The normative language definition lives in [`stdlib/kvlang/spec/`](stdlib/kvlang/spec/), written in kvlang and laid out into `/lib/kvlang/spec/…`. It is the single source of truth; this README is a derivative.

| Volume | Contents |
|--------|----------|
| [00 Introduction](stdlib/kvlang/spec/00-导言/) | Scope, normative language, reading conventions |
| [01 Lexical structure](stdlib/kvlang/spec/01-词法/) | Source structure, tokens, comments, identifiers, path literals, literals, operators and precedence |
| [02 kvspace model](stdlib/kvlang/spec/02-kvspace模型/) | Address space, structure domains, addressing and naming, the C ABI, XValue head wire format, the two array forms, instruction layout, vthread, system variables |
| [03 Type system](stdlib/kvlang/spec/03-类型系统/) | Kinds and fixed-width types, langtype, the map container, member access, ptr, struct, the head's three axes, wire layout, string encodings |
| [04 layout semantics](stdlib/kvlang/spec/04-layout语义/) | Instruction architecture, slot encoding, functions and write slots, control flow and its lowering, the layout pipeline and ABI, diagnostics |
| [05 runtime semantics](stdlib/kvlang/spec/05-runtime语义/) | Execution model, member access, calls, built-in operations and the C calling interface |
| [06 Compiler semantics](stdlib/kvlang/spec/06-编译器语义/) | The contract between the core and extension compilers: front-end/back-end operators, backend binding, operator versioning |
| [Appendix](stdlib/kvlang/spec/附录/) | The authoritative grammar: program structure, type expressions, instructions, expressions, control flow, builtins |
| [Design rationale](stdlib/kvlang/spec/设计理由/) | Non-normative rationale: storage/compute separation, program as data, code hierarchy, how to design a language |

A rendered view of the stdlib and spec is published at [kvlang.com/stdlib](https://kvlang.com/stdlib/).

## License

MIT — see [LICENSE](LICENSE)
