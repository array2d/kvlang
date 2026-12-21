# oldhero — archived kvlang implementations

This archive follows kvlang from the original Go implementation (then called dxlang) through three runtime designs. The code and design notes are frozen. Names such as `rwir`, build instructions, and references to the “current” runtime belong to the revision that introduced them.

## Execution models in development order

| Implementation | What it executed | Where to start reading |
| --- | --- | --- |
| [oldgo](oldgo/) · Go | The first end-to-end implementation parsed source, lowered it to `rwir` instructions, and interpreted them on a virtual CPU. | [Instruction execution](oldgo/kvcpu/execute.go) and [virtual threads](oldgo/vthread/) |
| [runtime](runtime/) · C | The first C interpreter followed the Go execution model. Later revisions added the `kvlangFastRun` fast path. | [Interpreter](runtime/src/kvcpu.c) and [fast path](runtime/src/kvcpu_fast.c) |
| [runtimec2](runtimec2/) · C++ | Two execution paths coexisted. `vmkv` read instructions from the key tree and `vmbin` ran binary instructions. | [vmkv](runtimec2/src/vmkv.cpp), [vmbin](runtimec2/src/vmbin.cpp), and [just-in-time compilation](runtimec2/src/jit/) |
| [runtimec](runtimec/) · C | [#639](https://github.com/array2d/kvlang/issues/639) used `binir` as the runtime instruction format. The interpreter dispatched binary operations and could run groups of them together. | [Instruction format](runtimec/binir/README.md), [interpreter](runtimec/runtime/interpreter.c), and [group execution](runtimec/binirgrouprun/grouprun.c) |

## Current implementation

In [#676](https://github.com/array2d/kvlang/issues/676), an `rwfunc` remains executable in KVSpace even when it cannot be compiled. [layout](../layout/) writes its definition under `/lib`. [runtimec3](../runtimec3/src/rwfunc.c) interprets the function and keeps its call frames under `/vthread`.

For eligible functions, [v9](../v9/src/compile.rs) can fuse calls and compile `foo` into a native `_foo` kernel. [`launchrwkernel`](../runtimec3/src/rwkernel.c) runs the compiled code. See the [project README](../README.md) for the current architecture and examples.
