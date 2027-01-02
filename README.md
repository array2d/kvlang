<div align="center">

<img src="docs/kvlang-mark.svg" width="104" alt="kvlang logo">

# kvlang

**One programming language for humans, agents, CPUs and GPUs**

[![CI](https://github.com/array2d/kvlang/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/kvlang/actions/workflows/ci.yml) [![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE) [![Tutorial Examples](https://img.shields.io/badge/tutorials-271%20CPU%20files-4c1)](tutorial/) [![Spec](https://img.shields.io/badge/spec-88%20chapters-blueviolet)](stdlib/kvlang/spec/)

**English** · [简体中文](README_CN.md)

</div>

## Choose the execution target with `on`

Functions run on the CPU by default. Add `on gpu/nvidia` after the output list to run a function on an NVIDIA GPU. The caller still writes `square(x)`.

```kv
def square(*[4]float64 #x) -> (*[4]float64 #y) on gpu/nvidia {
    index:int64 = 0
    while (index < 4) {
        (*y)[index] = (*x)[index] × (*x)[index]
        index = index + 1
    }
}

def show() -> () {
    x:[4]float64 = cuda/_fill4(1.0, 2.0, 3.0, 4.0)
    y:[4]float64 = square(x)
    result:[4]float64 = cuda/_d2h(y)
    println(result[3])
}
```

`show` runs on the CPU. It asks the GPU to create four values, calls `square` on the GPU, then explicitly copies the result back with `cuda/_d2h` and prints `16.0`.

[Run this example with TVM](workspace/676/tvm/README.md#on). To require the exact architecture of an RTX 2060, write `on gpu/nvidia/sm_75`. A non-default target requires a matching, up-to-date binary. If it is missing, stale or incompatible, the call fails. The formatter omits explicit `on cpu`.

## From a requirement to machine code

A requirement can come from a person or from a change in the world. A person expresses it as a top-level function with specific inputs and outputs. An AI agent implements that function using domain libraries. Compilers for different instruction set architectures turn the computations into machine instructions.

### Application logic · People define inputs and outputs, agents implement the function

A warehouse manager wants to know how much stock will remain after a batch of orders. The arrival of a new batch in the warehouse system can trigger the same calculation.

**A person defines the top-level function.** Choose names that make sense to the reader and write the signature `def process_orders(*int64 #initial_stock, *[]int64 #orders) -> (*int64 #remaining_stock)`.

- **Inputs** are a nonnegative initial stock count and the order quantities in arrival order. Each quantity must be positive.
- **Output** is the remaining stock. Fill each order in full if stock allows. Otherwise skip it and continue to the next order. Leave both inputs unchanged.

**An agent implements the function body.** The implementation below checks the inputs, calls `ship` for each order and writes the remaining stock. A separate test starts with 5 items, processes orders of `[3, 4]` and expects 2 left. People and agents can choose names in Chinese, English, French or Russian while following the same kvlang grammar.

```kv
def process_orders(*int64 #initial_stock, *[]int64 #orders) -> (*int64 #remaining_stock) {
    _assert(*initial_stock >= 0)
    stock:int64 = *initial_stock
    for (quantity in *orders) {
        _assert(quantity > 0)
        ship(quantity) -> (stock)
    }
    *remaining_stock = stock
}

def ship(*int64 #quantity) -> (*int64 #stock) {
    if (*quantity <= *stock) {
        *stock = *stock - *quantity
    }
}

def check_orders() -> () {
    orders:[]int64 = [3, 4]
    remaining:int64 = process_orders(5, orders)
    _assert(remaining == 2)
    println(remaining)
}
```

<details>
<summary>中文 · 处理订单(…)</summary>

```kv
def 处理订单(*int64 #初始库存, *[]int64 #订单) -> (*int64 #剩余库存) {
    _assert(*初始库存 >= 0)
    库存:int64 = *初始库存
    for (数量 in *订单) {
        _assert(数量 > 0)
        发货(数量) -> (库存)
    }
    *剩余库存 = 库存
}

def 发货(*int64 #数量) -> (*int64 #库存) {
    if (*数量 <= *库存) {
        *库存 = *库存 - *数量
    }
}

def 验收订单() -> () {
    订单:[]int64 = [3, 4]
    剩余:int64 = 处理订单(5, 订单)
    _assert(剩余 == 2)
    打印行(剩余)
}
```

</details>

<details>
<summary>Français · traiter_les_commandes(…)</summary>

```kv
def traiter_les_commandes(*int64 #stock_initial, *[]int64 #commandes) -> (*int64 #stock_restant) {
    _assert(*stock_initial >= 0)
    stock:int64 = *stock_initial
    for (quantité in *commandes) {
        _assert(quantité > 0)
        expédier(quantité) -> (stock)
    }
    *stock_restant = stock
}

def expédier(*int64 #quantité) -> (*int64 #stock) {
    if (*quantité <= *stock) {
        *stock = *stock - *quantité
    }
}

def vérifier_les_commandes() -> () {
    commandes:[]int64 = [3, 4]
    reste:int64 = traiter_les_commandes(5, commandes)
    _assert(reste == 2)
    afficher_ligne(reste)
}
```

</details>

<details>
<summary>Русский · обработать_заказы(…)</summary>

```kv
def обработать_заказы(*int64 #начальный_запас, *[]int64 #заказы) -> (*int64 #остаток) {
    _assert(*начальный_запас >= 0)
    запас:int64 = *начальный_запас
    for (количество in *заказы) {
        _assert(количество > 0)
        отгрузить(количество) -> (запас)
    }
    *остаток = запас
}

def отгрузить(*int64 #количество) -> (*int64 #запас) {
    if (*количество <= *запас) {
        *запас = *запас - *количество
    }
}

def проверить_заказы() -> () {
    заказы:[]int64 = [3, 4]
    результат:int64 = обработать_заказы(5, заказы)
    _assert(результат == 2)
    печатать_строку(результат)
}
```

</details>

Register the kernels first, then load the output libraries in order. The second command selects all four languages used above.

```bash
bin/kvlanglayout stdlib/stdio/print.kv "$store"
bin/kvlanglayout stdlib/print.kv "$store" --language=English,中文,français,русский
```

Load the four programs into the same KVSpace. Run `bin/kvlang run "$store" /lib/check_orders`. The other entry points are `/lib/验收订单`, `/lib/vérifier_les_commandes` and `/lib/проверить_заказы`. All four should print `2`.

### Libraries · Reusable operations for each domain

Application functions can call [`string/contains`](stdlib/English/string.kv) for text processing, [`net/http/get`](stdlib/English/net/http.kv) for network requests and [`ndarray/sum`](stdlib/English/ndarray.kv) for numerical work. [DeepX](https://github.com/array2d/deepx/tree/main/lib) provides functions and kernels for model training and inference at this layer.

Each language has its own directory. Its forwarding functions can use local names for libraries, functions and parameters. [`println`](stdlib/English/English.kv) and [`打印行`](stdlib/中文/中文.kv) pass the caller’s keys to the same top-level function [`14`](stdlib/print.kv). [`stdio/2`](stdlib/stdio/print.kv) chooses the separator and line ending, then calls [`stdio/_write`](rwkernel/stdio/_write.c).

```kv
def println(*[]bit... #values) -> () {
    14(*values...)
}
```

Each fully qualified library numbers its functions from 1. The top-level `1`, `skeleton/1` and `graphics/1` refer to three distinct functions. Existing numbers stay fixed. The default is English. Only the selected module’s functions get language entries. External libraries choose their own names.

[`animation/position`](stdlib/English/animation.kv) and [`动画/位置`](stdlib/中文/动画.kv) both call [`animation/7`](stdlib/animation/trajectory.kv). You can load the [timing functions](stdlib/animation/timing.kv) from that library separately. The [language guide](kvlanglayout/README.md#标准库的语言入口) shows how to choose one or more of the ten languages.

### Machine code · Compilers target different instruction set architectures (ISAs)

One function can have multiple compiled implementations. Each compiler generates instructions for its target architecture. At execution time, `runtimec3` selects the implementation that matches the device.

- **CPU support is available.** [v9](v9/) uses LLVM to compile eligible computations to AArch64 or x86-64 machine code. For example, v9 can compile `ship` into the native kernel `_ship`, which `process_orders` can then call.
- **GPU compilation is experimental.** Alongside [handwritten CUDA kernels](tutorial/cuda/), the [#708 prototype](https://github.com/array2d/kvlang/issues/708) compiles selected elementwise loops through Apache TVM and `nvcc`. `rwkernelcuda` publishes the resulting `cubin` to KVSpace. The runtime launches it on the GPU. Direct PTX generation remains open.
- **3D graphics.** Write vertex and fragment functions [in KVLang](tutorial/3d/trefoil/shader.kv) with `on gpu` and compile them to the OpenGL Shading Language (GLSL) using [`rwkernelglsl`](tool/glsl/). You can also [call handwritten GLSL](tutorial/3d/trefoil/render.kv) with separate [vertex](tutorial/3d/trefoil/knot.vert) and [fragment](tutorial/3d/trefoil/knot.frag) files. On Apple M4 and NVIDIA RTX 2060, the two paths produce identical color and depth buffers on each device.

> [!IMPORTANT]
> **The specification is the single source of truth.** Language facts live in [`stdlib/kvlang/spec/`](stdlib/kvlang/spec/) — 84 chapters of normative text plus the authoritative grammar, written in kvlang itself and laid out into `/lib/kvlang/spec/…`. Any change to language behavior is spec-driven: edit the spec clause and its anchored example first, then the implementation, until the anchored tutorials pass on every backend. When spec and implementation disagree, the spec wins and the implementation is the defect. This README is a teaching derivative.

## Contents

- [Execution architecture](#execution-architecture)
- [From score to _score](#from-score-to-_score)
- [Use cases](#use-cases)

- [Repository Layout](#repository-layout)
- [Getting Started](#getting-started) — [Install](#install) · [Quick Start](#quick-start-from-source)
- [Language Guide](#language-guide) — [Ten Rules](#ten-rules-read-this-first) · [Program Structure](#program-structure) · [Write Forms](#write-forms--and--) · [Types](#types) · [langtype](#langtype-two-forms) · [Arrays](#ndarray) · [Maps and struct](#maps-member-access-and-struct) · [Pointers](#pointers) · [Control Flow](#control-flow-inside-rwfunc-bodies-only) · [Operators](#operators) · [Builtins](#builtins) · [Worked Example](#worked-example)
- [Tutorial](#tutorial)
- [Benchmark](#benchmark)
- [Specification](#specification)
- [License](#license)

## Execution architecture

kvlang addresses code and data in one KVSpace tree. `runtimec3` can interpret a `rwfunc` or launch a published `rwkernel`. A kernel can have several builds. Its `.isa` key selects the target architecture.

[Proposal #676](https://github.com/array2d/kvlang/issues/676) separates what a function reads and writes, how much work a kernel performs in one call, and which instructions the processor executes. Several functions can fuse into one kernel, or one function can split into several kernels, while the caller keeps the same read/write interface.

![runtimec3 interprets a function in KVSpace. v9 compiles CPU code. runtimec3 dispatches CPU and independently compiled CUDA kernels through launchrwkernel.](docs/kvlang-architecture.en.png)

1. **rwfunc · Definitions** [`kvlanglayout`](kvlanglayout/) writes source, parameters and instructions to `/lib/`. The [interpreter](runtimec3/src/rwfunc.c) reads the instruction table and binds arguments to the caller’s keys.
2. **rwkernel · Compilation** [`v9`](v9/) fuses eligible KVLang functions and C operations for the CPU. [`rwkernelcuda`](tool/publish.c) reads CUDA source and parameter slots from KVSpace, invokes NVIDIA’s `nvcc`, validates the result on the target GPU and publishes it to KVSpace. Both artifacts can live under one name, for example `/lib/arithmetic/_add/cpu/x86_64` and `/lib/arithmetic/_add/gpu/sm_75`.
3. **ISA · Dispatch** [`launchrwkernel`](runtimec3/rwkernellaunch/launch.c) checks the full architecture in `.isa` against the artifact and the active device. The [CPU launcher](runtimec3/rwkernellaunch/cpu/native.c) reuses executable pages on AArch64 and x86-64. The optional [CUDA launcher](runtimec3/rwkernellaunch/gpu/cuda.c) loads a device binary from KVSpace and calls `cudaLaunchKernel`.

[`rwkernellayout`](rwkernellayout/) registers standalone source files using the signature on the first line. A `.kv` file can call a kernel but cannot contain its implementation. A handwritten implementation targets `cpu` by default. The [multi-target example](tutorial/cuda/test.py) defines `def arithmetic/_add(int64 #left, int64 #right) -> (int64 #result)` and a second implementation with the same signature ending in `on gpu/nvidia`. The call stays `result = arithmetic/_add(left, right)`. The compiler selects the longest matching prefix of complete [architecture path segments](kvlanglayout/README.md).

CUDA kernels accept scalars and `ndarray` keys. The shape stays in `langtype`. The [dot product](tutorial/cuda/03-dot-product.kv) initializes two vectors on the GPU and copies only the result back with `cuda/_d2h`. The [activation](tutorial/cuda/04-activation.kv) uses `cuda/_h2d` to upload an existing CPU matrix, updates it in place on the GPU and downloads a separate CPU copy. The [GPU test](runtimec3/rwkernellaunch/tests/cuda.cu) checks storage, types and both transfer directions. The default build needs no CUDA toolkit.

## From score to _score

`score(3, 4, 5)` calls `affine` to get 17, then squares it to produce **289**.

```kv
def affine(*int64 #value, *int64 #scale, *int64 #bias) -> (*int64 #result) {
    *result = _add(_mul(*value, *scale), *bias)
}

def score(*int64 #value, *int64 #scale, *int64 #bias) -> (*int64 #result) {
    shifted:int64 = affine(*value, *scale, *bias)
    *result = _mul(shifted, shifted)
}
```

Interpreting `score` calls `_mul → _add → _mul`. During compilation, `v9` inlines `affine` and uses the LLVM C++ API to generate `_score`. Calling `_score` takes one kernel launch. In the AArch64 example, `madd` computes the multiply-add and `mul` squares the result.

```text
/lib/score/.param/[0,-1]    *int64 #value
/lib/score/.text/[1,0]      rwfunc    affine
/lib/score/.text/[2,0]      rwkernel  _mul
/lib/_score/.isa            cpu/arm/aarch64
/lib/_score/cpu/aarch64     [N]uint8
```

The last row holds N bytes of machine code. The original function remains at `/lib/score`. The loader and dispatcher check source timestamps for both `score` and `affine` to prevent stale code from running. See [compilation, loading and batched calls](v9/docs/runtime-data.md).

## Use cases

- [**Console programs and command-line scripts**](tutorial/console/) include eight examples spanning interactive input, text and binary pipelines, word counts, file reports and child processes. Tests check standard output, standard error and exit status separately.
- [**Browser interfaces**](tutorial/web/01-counter.kv) use KVLang functions marked `on wasm32` to create elements and respond to clicks. In the [tutorial playground](tutorial/README.md#浏览器), select a `vid` to pause or resume a run and inspect its KVSpace.
- [**Web services**](tutorial/webserver/http_service.kv) use KVLang for routing and HTTP status selection. v9 fuses the string comparisons and route into a CPU function. [Compare both execution modes with Lua and Go](benchmark/web/).
- [**Databases**](tutorial/database/) store indexed tables under `/db/` in KVSpace. Join orders with prices across processes or run parameterized queries on [SQLite and MySQL](tutorial/README.md#sqlite-与-mysql).
- [**Media and signal processing**](tutorial/media/) filter multichannel WAVE audio in blocks, mirror RGB video and compute a frame-by-frame luminance timeline at a rational frame rate.
- [**Knot Isles**](tutorial/3d/islands/) is a playable third-person game. Use the keyboard and mouse to collect three trefoils. The [main loop](tutorial/3d/islands/play.kv) polls one KVSpace device snapshot per frame. [Watch the playthrough](site/public/tutorial/3d/islands.mp4) or run `make play-knot-isles` with `KVSPACE_SRC` set.
- [**Princess Andor · Starlight**](tutorial/3d/starlight/) uses a [single motion track](tutorial/3d/starlight/solo.kv) to pose different skeletons. KVLang [directs ten shots](tutorial/3d/starlight/plan.kv) and Blender renders the scene. [Watch the film](site/public/tutorial/3d/starlight.mp4) (19.8 seconds).
- [**3D rendering**](tutorial/3d/) writes RGBA colors and depth to KVSpace arrays. Run `python3 -B tutorial/3d/test.py --output-directory ./build/frames` with Pillow installed to render three scenes, compare both shader paths pixel by pixel and test cross-process recovery. Add `--cuda` on a CUDA-enabled NVIDIA build to compare both mesh generators.
- **deepx** describes model structure and operator dependencies in kvlang so a compiler can choose fusion boundaries for each target.
- **byteseek** uses KVSpace paths to access definitions and data, letting an agent inspect and edit the computations it runs.

## Repository Layout

```
kvlang/
├── runtimec3/            C11 interpreter and rwkernel loader for #676
├── v9/                   rwfunc fusion and LLVM code generation
├── kvlanglayout/         KVLang syntax, type checking and program layout (Rust)
├── rwkernellayout/       Foreign source and signature registration (Rust)
├── rwkernel/             C kernel sources and host entry point
├── stdlib/               standard library; stdlib/kvlang/spec/ is the specification
├── tutorial/             examples, which double as the conformance suite
├── benchmark/            cross-language, cross-backend benchmarks
├── extruntime_tutorial/  example extension runtimes: json (Go), numpy (Python)
├── extensions/kvlang/    VS Code language support for .kv files
├── site/                 source of kvlang.com
├── oldhero/              archived oldgo/, runtime/, runtimec/ (#639), runtimec2/
├── docs/                 logo and architecture figures
├── article/              design essays
└── ci/                   build dependencies
```

## Getting Started

### Install

```bash
curl -fsSL https://raw.githubusercontent.com/array2d/kvlang/main/install.sh | sh
```

The installer selects the **latest** release for `linux-x86_64` or `darwin-arm64`. It installs to `/usr` on Linux and `/usr/local` on macOS. Builds with `libv9` require the matching LLVM and Clang shared libraries on the target machine, including for interpreted runs.

```bash
PREFIX=/opt/kvlang VERSION=v0.2.18 sh install.sh   # override prefix / pin a version
```

The current build provides `kvlang`, `kvlanglayout`, `rwkernellayout`, `kvspace` and `v9`. Both `bin/v9` and `runtimec3` link to `libv9.so` on Linux or `libv9.dylib` on macOS. The [C interface](v9/include/kvlang/v9.h) compiles and publishes functions directly in the caller's KVSpace.

### Quick Start (from source)

From the repository root, set `KVSPACE_SRC` to the local KVSpace source directory. Install a C toolchain, CMake, Rust, a C++23 compiler, Clang and LLVM 23 or newer with development headers. Host kernels also require pkg-config, SQLite 3.37 or later, the static library for json-c 0.19 or newer, libcurl, readline, zlib, static libpng 1.6 and SDL 2.0.18 or later. CMake fetches the pinned cgltf headers for binary glTF. macOS provides the OpenGL framework and Homebrew provides `sdl2-compat`. On Ubuntu install `libegl-dev libgl-dev libopengl-dev libpng-dev libsdl2-dev` and an OpenGL driver. The rendering tests also use Python with Pillow. CMake enables the optional [MySQL connector](tutorial/README.md#sqlite-与-mysql) when pkg-config finds mysqlclient.

```bash
make kvlanglayout rwkernellayout runtimec3 v9 KVSPACE_SRC="$KVSPACE_SRC"
```

Register the C kernels and function definitions in one KVSpace, then run the entry with runtimec3.

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/kvlanglayout tutorial/cpu/01-basics/hello.kv "$store"
bin/kvlang run "$store" /lib/test
```

### Program arguments and key bindings

`run` consumes host options up to the `/lib/` entry. Every word after that path belongs to the program, including `--`, `_` and empty strings. This prints `--help`, `two words` and `_` on separate lines.

```sh
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def show(*'[int64]'[]char/utf32 #arguments) -> (*uint8 #exitcode) {
    count:int64 = kvspace/_listlen(*arguments/)
    index:int64 = 0
    while (index < count) {
        println((*arguments)/{index})
        index = index + 1
    }
    *exitcode = 0
}
KV
bin/kvlang run "$store" /lib/show --help "two words" _
```

Arguments form a group of UTF-32 strings with `int64` keys starting at 0. The entry path is excluded. No arguments gives an empty group. An entry can omit the read parameter when invoked without arguments. A required `*uint8` output sets the process exit code on normal completion. Without that output, success returns 0.

Use `bin/kvlang call "$store" /lib/tutorial/predict --read=/weights --write=/output` to bind existing paths. Supply the read keys in order, then the write keys. Use `_` for an unbound optional slot. A shared read/write key appears only on the write side. Both commands bind fixed paths automatically. A successful `call` returns 0 regardless of the values written.

`--pauseafterinstructions=N` pauses after N interpreted instructions. Entering a function counts as one. Each invocation starts a fresh count. Place options before the entry for `run` and after the function or thread identifier for `call` and `resume`. A pause prints `paused vid=N` to standard error. Use `bin/kvlang resume "$store" "$vid"` to continue with the same bindings. Pausing returns 0 without delivering a partial exit code.

For a separate execution report, use `bin/kvlang run "$store" --executionreportdescriptor=3 /lib/show hello 3>report`. The writable descriptor must be at least 3. It receives `started N` followed by `paused N`, `done N CODE` or `error N`, one line each. The host then omits thread notices from standard error. Pass the descriptor again on each resume.

Use `--hot=N` with `run`, `call` or `resume` to compile a loop in the current process on its Nth backedge. The runtime reuses valid code in KVSpace and keeps interpreting loops that v9 cannot fuse. Without `--hot`, running a function never requests new compilation.

Use `bin/kvlang discard "$store" "$vid"` to remove a paused, completed or failed thread and release its local tensors. Caller keys retain their current contents. Only one process may take over a thread. Wait for the pause or process exit before reusing its identifier.

A C caller hands a thread to another process with `yieldvthread(&runtime, vid)`. The next owner calls `claimvthread(&runtime, vid)` once before continuing. The command line handles both operations automatically.

Use `bin/kvlang run "$store" --pauseafterinstructions=0 /lib/test` to bind the entry and pause before its first instruction. A scheduler can pass the resulting identifiers to one `bin/kvlang resume "$store" --channel=FD` process over an inherited bidirectional descriptor. Send one decimal identifier followed by a newline. The reply is `identifier status` followed by a newline, with zero for success and a negative error number for failure. Standard input and output belong to the program. Closing the channel ends the process. The [CUDA tutorial](tutorial/cuda/test.py) uses a socket pair to submit requests.

Pass the KVSpace source directory explicitly. The build fetches the [kvlangxvalue](https://github.com/array2d/kvlangxvalue) commit pinned in [deps.json](deps.json). It supplies the xvalue library and headers for kvlanglayout, rwkernellayout, runtimec3 and v9. Its repository also contains [kvi](https://github.com/array2d/kvlangxvalue/tree/main/kvi) and the [C, C++, Python and Rust tutorials](https://github.com/array2d/kvlangxvalue/tree/main/tutorial).

```bash
make check-kvspace-head KVSPACE_SRC=/path/to/kvspace
make kvlanglayout rwkernellayout runtimec3 v9 KVSPACE_SRC=/path/to/kvspace
```

**Backend** is chosen at link time, not by DSN. The `KVSPACE` DSN names a store; `libkvspace` accepts only `shm://` and returns NULL for any other scheme (no runtime dispatch, no `dlopen`).

## Language Guide

### Function signatures and in-place updates

A named parameter starts with its type, followed by `#name`. For a parameter declared as `*int64 #a`, the function accesses the caller’s key through `*a`. Each key appears on only one side of the signature. Read parameters go on the left of `->`. Outputs and in-place updates go on the right.

```kv
lib main/ {
    def add(
        *int64 #a, *int64 #b
    ) -> (*int64 #c) {
        *c = *a + *b
    }

    def add_to(
        *int64 #delta
    ) -> (*int64 #total) {
        *total = *total + *delta
    }
}

def test() -> () {
    total:int64 = main/add(7, 3)
    main/add_to(5) -> (total)
    println(total)
}
```

- **Write only.** `add` reads both inputs and writes `*c` on every normal return. The inferred result is `W`.
- **Read and update.** `add_to` declares `total` once on the write side. The layout tool infers `RW` because the body reads and writes the same key on every normal return.

The first call initializes the local slot `total:int64` to 10. The second updates it to 15. The `name:type` syntax declares a local slot. A function signature uses `type #name`.

### Ten Rules (read this first)

1. Multiplication is `×`, division is `÷`. `*` is not multiply (it is the pointer / dereference operator). `/` is not divide (it is the path separator and comment marker).
2. There is no `int` / `float` / `char` shorthand and no `object`. Numbers have explicit widths (`int64`, `float64`, …). Strings use `[]char/<encoding>`. Use `def Name/ { … }` to define a record and `r/:Name/ = {k=v}` to create one.
3. Write assignments as `target = expression` and comparisons as `a == b`. Definitions use `->` between read and write parameters. Calls use `->` when any output can be read.
4. One instruction per line, clearest; `;` is equivalent to a newline (`a = 1; b = 2` is legal).
5. Use `//` for line comments and `/* */` for nested block comments. In signatures, `#name` labels a parameter after its type.
6. Strings are only `"…"` (escaped) or `r"…"` / `r#"…"#` (raw). No `"""` triple quotes, no backticks.
7. Read parameters are read-only. Declare a key that may change once on the write side. The layout tool infers access from the function body and checks any explicit contract.
8. Array types carry a `[]` prefix, as in `a:[]int64 = [1, 2, 3]`. Every group name ends in `/`, including type references and arguments. Give an empty map an explicit type, as in `d/:'[]char/utf32'int64 = {}`.
9. `+` only joins like with like: char+char concatenates, number+number adds; `"label" + n` is a TypeError. For labeled output use multiple arguments: `println("answer =", n)` (space-separated).
10. Functions pass results through write parameters. For `def f(*int64 #x) -> (*int64 #result) { *result = *x + 1 }`, the call `y:int64 = f(3)` writes 4 into `y`.

### Program Structure

A file can contain `lib` blocks, function definitions, record definitions such as `def Name/ { … }`, and instructions. Library names end in `/`. A function named `add` inside `lib mylib/ { … }` lives at `/lib/mylib/add/`. Call it as `mylib/add(...)` without an `import`. Every parameter must carry a type annotation.

```kv
def test() -> () {
    total:int64 = 0
    i:int64 = 1
    while (i <= 5) {
        total = total + i
        i = i + 1
    }
    println(total)
}
```

Run `bin/kvlang run "$store" /lib/test` to call `def test()` and print `15`. Use `if`, `while` and `for` inside ordinary function bodies.

### Assignment and write parameters

```kv
x:int64 = 40 + 2
total:int64 = main/add(x, 3)
main/add_to(5) -> (total)
println(total)
```

Call a function with no outputs directly. When all outputs are write-only (`w` or `W`), bind them on the left of `=`. If any output can be read, put every output in parentheses after `->`, in declaration order. Keep `_` in each unbound optional slot. Both forms bind the original keys. KVSpace uses negative indexes for reads and positive indexes for writes.

A call can initialize a local scalar only if it writes the key on every normal return and never reads it before the first write. A call that produces one independent result can appear inside an expression, as in `println(main/add(7, 3))`.

**Read access extends to members and indices.** Read slots accept `r` or `R`. Write slots accept `w`, `W`, `rw`, `rW`, `Rw`, or `RW`. Lowercase permits an operation. Uppercase also requires it on every normal return for a bound key. Handwritten kernels default to `r` on the left and `W` on the right. A write followed by a read counts as both.

### Types

Declare a single-value type with `def Child Parent`. A read parameter can accept descendants of its declared type. `[n]bit` constrains the encoded width and `[]bit` accepts any single value. Both `uint8` and `bool` occupy one byte. Only 0 and 1 are valid boolean encodings. Both sides of `_copy` must have the same concrete type.

```kv
def float4/e2m1 [4]bit
def float8/e4m3 [8]bit

def example() -> () {
    x:float4/e2m1 = 1.5
    v:[3]float4/e2m1 = [1.0, -1.0, 2.0]
    numeric:float8/e4m3 = 56.0
    raw:uint8 = 56
    xvalue/_setlangtype() -> (raw:float8/e4m3)
    println(xvalue/_bodylen(x), xvalue/_bodylen(v))
}
```

`example` prints `1 2`. A 4-bit scalar uses the low half of one byte. Arrays pack two values per byte, low bits first, with zero padding in the final byte. Float literals require a decimal point. The numeric literal `56.0` encodes as `0x66`. Changing the type of `raw` preserves `0x38`, which represents `1.0` in the new format. In-place type changes require an initialized local in the current frame whose address has never been taken.

### langtype: two forms

A value has one concrete **langtype**. Each parameter is described by a **def langtype** entry under `.param/`. A function declares one target type per parameter. A read-write kernel can list accepted types with `|` and must handle each of them.

### ndarray

An `ndarray` holds contiguous elements of one type in a single xvalue. Its `langtype` carries the shape and element type. A `map` is a group of independently addressed keys. The same scope can hold both `data` and `data/`. Use `data[1]` for an array offset and `data/1` for an integer key.

```kv
def test() -> () {
    values:[]int64 = [7, 2, 9, 4]
    other:[]int64 = ndarray/_copy(values)
    other = ndarray/_set(1, 99)
    axes:[]int64 = ndarray/_shape(other)
    println(values[1], other[1], ndarray/_numel(other), axes[0])
}
```

This prints `2 99 4 4`. Use `a:[5]int64 = ndarray/_fill(7)` to initialize five elements and `[+]int64` for an array that can change shape in place. See the [array functions](stdlib/ndarray/algorithms.kv) and the [top-level functions for native maps](stdlib/map.kv). The latter provide `from_ndarray` and `append` for integer keys and values.

### Maps, Member Access, and struct

Maps and records are xvaluegroups. End a group definition or declaration with `/`. Access a member with one separator, as in `names/a`. Use `names/{key}` for a dynamic key.

```kv
def test() -> () {
    names/:'[]char/utf32'int64 = {}
    names/a = 10
    key:[]char/utf32 = "a"
    value:int64 = names/{key}
    numbers/:'int64'int64 = {}
    numbers/200 = value
    println(numbers/200)
}
```

This prints `10`. Each path segment has a type. The final segment of `numbers/200` is an integer. The final segment of `names/200` is a string. Tuples and complex objects cannot serve as keys.

A record definition starts with `def Point/`. Its final name segment cannot start with `_`. Here a function initializes both fields.

```kv
def Point/ {
    x:int64=0
    y:int64=0
}
def set_point(*int64 #x, *int64 #y) -> (*Point/ #point) {
    (*point)/x = *x
    (*point)/y = *y
}
def test() -> () {
    p/:Point/ = set_point(3, 4)
    println(p/x, p/y)
}
```

This prints `3 4`. The prototype lives at `/lib/Point/`. Use the full group name `Point/` as the type and `p/` as an argument. The caller declares `p/:Point/`, and the function accesses its field through `(*point)/x`.

### Pointers

For a local `x:T`, `vthread/_abskey(x)` returns a `*T` containing the absolute binary path to the original key. Read or write it through `*p`. For a group, `vthread/_abskey(point/)` preserves the trailing slash. Use `(*p)/x` to reach a member. The infix operator `&` computes bitwise AND.

The thread number from `vthread/_vid()` is a `uint64`. The frame number from `vthread/_stackid()` is a `uint32`. `vthread/_stackkey()` returns the current frame path as UTF-32 text, such as `/vthread/@uint64:42/@uint32:2/`. Use `kvlang/_printstack(vthread/_vid())` to inspect the current thread.

`base/k` selects the literal key `k`. `base/{k}` uses the value of `k`. Dereference a pointer before selecting a member, as in `(*p)/{k}`.

### Control Flow (inside rwfunc bodies only)

```kv
if (c) { … } else if (c2) { … } else { … }
while (c) { … }
for (e in arr) { … }        // iterates an ndarray
break / continue
return                      // no return value
```

Use [`for (fahr in data/)`](tutorial/cpu/03-control/for.kv) to iterate over values in a map. The trailing `/` identifies the group. For a UTF-32 string, [`for (character in *text)`](stdlib/string/index/trie.kv) yields one `char/utf32` per code point. `kvlanglayout` lowers control flow to instructions such as `_goto` and `_branch`.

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
**Type constructors:** `bool` `int8` … `int64` `uint8` … `uint64` `float32` `float64` `char/utf32` `char/utf8` `char/ascii`; container constructors `map/_new` `ndarray/_fill` `struct/_new`
**`ndarray/`**  `_at` `_copy` `_fill` `_numel` `_reinterpret` `_reshape` `_set` `_shape` `_slice`

**`xvalue/`**  `_bodylen` `_langtype`

**`string/`**  `_char` `_cmp` `_concat` `_encode` `_find` `_formatint` `_len` `_ord` `_slice`. Load [stdlib/string/manipulation.kv](stdlib/string/manipulation.kv) to parse an integer with `(value:int64, valid:bool) = string/parseint64(text, 10)`.
**`kvspace/`**  `_listat` `_listlen`
**`time/` / `time/duration/` / `random/`:** `now` `sub` `add` `before` `after`; `nanos` `millis` `seconds` `minutes` `hours` and the `as_*` forms; `uint64` `int63` `intn`
**`vthread/`**  `_abskey` `_stackid` `_stackkey` `_vid`

`runtimec3` accesses only KVSpace. The host handles standard streams through `stdio/`. Load [stdlib/stdio/print.kv](stdlib/stdio/print.kv) followed by [stdlib/print.kv](stdlib/print.kv) for `print` and `println` on standard output and `stdio/printerror` and `stdio/printerrorln` on standard error. Load [stdlib/stdio/stream/input.kv](stdlib/stdio/stream/input.kv) for `stdio/stream/readline`, `stdio/stream/readbytes` and `stdio/stream/isterminal`.

```kv
def test() -> () {
    if (stdio/stream/isterminal(0)) { stdio/printerror("name? ") }
    (line:[]char/utf32, hasline:bool) = stdio/stream/readline()
    if (hasline) {
        println("Hello", line)
    } else {
        stdio/printerrorln("End of input")
    }
}
```

`stdio/stream/isterminal(0)` checks whether standard input is a terminal. Pass 1 for standard output or 2 for standard error. `stdio/stream/readline()` strips the line ending. A blank line returns `("", true)`. End of input returns `("", false)`. Read errors stop execution. Use `stdio/_printf` for C-style formatting on standard output.

For a [binary pipeline](tutorial/console/copy_bytes.kv), `data:[]uint8 = stdio/stream/readbytes(limit)` reads up to a positive byte limit. A short read can be followed by more data. Only an empty array signals end of input. `print(data)` writes the original bytes.

Use `ndarray/_reinterpret` to read the same bytes with a different element type. Use `string/_encode` to convert text between encodings. The [standard library](stdlib/) composes these operations in KVLang.

### Worked Example

```kv
def test() -> () {
    s:[]char/utf32 = "hello"
    n:int64 = string/_len(s)
    println(n)                  // 5

    a:[]int64 = [1,2,3,4]
    acc:int64 = 0
    i:int64 = 0
    while (i < ndarray/_numel(a)) {
        e:int64 = ndarray/_at(a, i)
        acc = acc + e
        i = i + 1
    }
    println(acc)                // 10

    d/:'[]char/utf32'int64 = {}
    d/a = 10
    x:int64 = d/a
    println(x)                  // 10
}
```

For an LLM-oriented one-page summary of the language, see [`stdlib/kvlang/kvlangbrief.kv`](stdlib/kvlang/kvlangbrief.kv).

## Tutorial

The [tutorial guide](tutorial/README.md) covers [eight console programs](tutorial/console/), [three browser examples](tutorial/web/), [five web server examples](tutorial/webserver/), [databases](tutorial/database/), [media and signal processing](tutorial/media/), [3D graphics and animation](tutorial/3d/), [271 CPU files](tutorial/cpu/) and [four CUDA examples](tutorial/cuda/). Run the 21 [pending cases](tutorial/pending/) separately with `tutorial/test.py --pending --kvspace=shm:///tmp/tutorial`. Start with [a loop](tutorial/cpu/03-control/while.kv), [an in-place update](tutorial/cpu/12-struct/09-ptr-param-mutate.kv) or [LeetCode 202](tutorial/cpu/08-leetcode/202_happy_number.kv). The [LeetCode collection](tutorial/cpu/08-leetcode/) keeps all 88 files together.

Run one CPU example after building KVLang.

```bash
python3 tutorial/test.py --kvspace=shm:///tmp/tutorial --filter=08-leetcode/202_happy_number.kv
```

[Mixed execution](tutorial/cuda/02-mixed.kv) multiplies and subtracts on the CPU and sends the addition to CUDA. Use `make rwkernelcuda KVSPACE_SRC="$KVSPACE_SRC"` and `python3 -B tutorial/cuda/test.py --layout-only` to check all four programs without a GPU. On a supported NVIDIA host, `make test-cuda KVSPACE_SRC="$KVSPACE_SRC"` builds the CUDA launcher and runs the examples.

To keep GPU tensors alive across processes, start `bin/kvlang holder "$store"` in a separate terminal. Pause with `--pauseafterinstructions=N` and resume with `bin/kvlang resume "$store" "$vid"`. The [CUDA tutorial](tutorial/README.md#跨进程恢复显存张量) shows how to run the dot product across three processes. The holder must stay alive until the final readback.

Before reusing a tensor, run `bin/kvlang holder "$store" --check /weights` with its KVSpace key. The command succeeds only while the current holder owns the recorded allocation. Restarting the holder requires uploading the weights again.

## Benchmark

The [benchmark harness](benchmark/README.md) runs ten programs at three input sizes each. Every row compares interpreted KVLang, automatic v9 fusion, C, Rust and Python. The two KVLang runs use separate KVSpace instances. Only the fusion run invokes v9, which selects functions and regions across `/lib/`.

Ten cases: `binary_search`, `binary_trees`, `fib`, `hash_table`, `iops`, `k_nucleotide`, `matmul`, `nqueens`, `prime_sieve`, `quicksort`.

```bash
python3 benchmark/run.py -k iops --no-write
python3 benchmark/run.py --check-fusion
python3 benchmark/run.py --show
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
