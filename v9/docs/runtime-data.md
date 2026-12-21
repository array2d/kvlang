# 从 rwfunc 到 CPU rwkernel

`layout` 把源码写入 KVSpace。runtimec3 解释 `/lib` 中的 rwfunc，v9 从同一份数据生成 LLVM 中间表示，再交给 Clang 编译。两者都从 `.text` 和 `.param` 读取定义。v9 记录入口、所有展开函数和参与融合的实现各自的 `‥ctime`。`.src` 用于回看源码。

## 函数与调用点

以 `score(value, scale, bias)` 为例，layout 写入以下槽位。表格按执行行号升序排列。

| 键 | langtype | body |
| --- | --- | --- |
| `/lib/score/.text/[0,0]` | `rwfunc` | 读 3，写 1，定长 |
| `/lib/score/.text/[1,0]` | `rwfunc` | 读 3，写 1，定长，目标 `affine` |
| `/lib/score/.text/[2,0]` | `rwkernel` | 读 2，写 1，定长，目标 `_mul` |
| `/lib/score/.text/[3,0]` | `rwkernel` | 读 0，写 0，定长，目标 `_return` |

每行第零列的前五字节依次为两个小端 uint16 读写数量及一个 uint8 变长标志。指令行在其后存放目标名的 UTF-8 字节。第 i 个输入在负列，第 i 个输出在正列，i 从 1 开始。参数类型取自 `/lib/score/.param/[0,±i]`。参数和局部变量在当前调用帧中绑定。解释器遇到 rwfunc 调用时新建帧，遇到 `_return` 时把结果交给调用方。

## 解释控制流

`interpretrwfunc` 以同步调用方式执行固定数量的 `int64` 和 `bool` 参数。每个参数占一个 64 位槽，布尔值为 0 或 1。调用帧保存在当前进程中，函数定义和指令仍从 KVSpace 读取。此接口不提供虚拟线程的持久化或恢复。

- 从 `.text/[1,0]` 开始，普通指令完成后进入下一行。
- `_goto` 读取第一个参数中的目标行号。`_branch` 要求第一个参数为布尔值，真时跳到第二个参数指定的行，假时跳到第三个。跳转直接设置当前行号。layout 将 `while`、`break` 和 `continue` 转成这两种指令。
- 调用 rwfunc 时，父帧停在调用行，子帧独立保存行号、局部变量和结果。`_return` 核对全部结果后，按调用行的写槽顺序回传，父帧推进一行。根帧返回前不写调用方的结果数组。
- 同一个解释循环处理直接和间接递归。沿用旧解释器的 256 帧上限，根帧计入总数。超限返回 `-EOVERFLOW`，执行失败会释放整条调用链。
- `_goto`、`_branch`、`_return` 是解释器专用的根名称。包内同名入口仍按完整调用名分派。

整数除法向零截断，余数与被除数同号。最小有符号整数除以 −1 时结果按 64 位回绕，余数为零。除数为零时在写出整批结果前返回 `-EDOM`。移位量取低 6 位，右移保留符号。

## 从 rwkernel 源码继续融合

每份实现用函数名作文件名。以 `rwkernel/_neg.c` 为例，首行 `// def rwkernel _neg(int64 #value) -> (int64 #result)` 由 layout 按 kvlang 声明解析。C 入口为 `uint64_t rwkernel_neg(uint64_t value)`，按 64 位槽传递整数位模式。库内的声明保留完整调用名，例如 `a/_neg`。相同末段的实现分别编译，查找时使用全名。

```sh
bin/kvlanglayout rwkernel "$store" clang rwkernel/*.c
```

编译器由导入命令指定。每个名称可以分别保存 C（`.c`，`clang` 或 `gcc`）、CUDA（`.cu`，`nvcc`）、Rust（`.rs`，`rustc`）实现，各语言共享同一份读写签名。文件名、声明或编译器不匹配会导致登记失败。以 C 为例，键按名称升序列出。

| 键 | langtype | 内容 |
| --- | --- | --- |
| `/lib/_neg` | `def rwkernel` | 读写数量和变长标志 |
| `/lib/_neg/.implementation/c/compiler` | `[]char/utf8` | `clang` |
| `/lib/_neg/.implementation/c/source` | `[]char/utf8` | 包含声明的完整源文件 |
| `/lib/_neg/.implementation/c/‥ctime` | `int64` | 本份实现的变更时间 |
| `/lib/_neg/[0,±1]` | `def langtype` | 两个参数都是 `int64` |

v9 优先直接生成已知操作的 LLVM 指令。遇到其余调用时，当前实验接受定长、至少一个普通 `int64` 输入、一个普通 `int64` 输出、编译器为 Clang 的 C 实现。只导入可信、自包含的源文件。v9 从 KVSpace 取回源码，把每个不同的实现单独交给 Clang。它检查 Clang 输出的 LLVM 文本，只接受单个函数中的 64 位加减乘、位运算、受限移位和返回。移位量须为 0 到 63 的常量或经过 `& 63`。外部调用、访存、分支和未识别的指令都使本次融合失败。`_div`、`_mod` 还依赖解释器的批量除零检查，保留调用边界。

例如，`opposite` 先调用 `_neg(value)` 再加 3。v9 把验证过的函数体设为 LLVM 内部函数，和调用者一起优化，最终只剩 `sub i64 3, %input0` 这一条算术指令。若仍有调用或额外函数，v9 拒绝发布。当前 CUDA 输出不能引用 CPU 实现。

源码或编译器改变后重新导入，对应语言的 `‥ctime` 更新。重复导入相同内容保持原值，其他语言的变更不会使 C 产物失效。runtimec3 从 KVSpace 校验这些依赖。根目录下的 `rwkernel/_*.c` 在构建 runtimec3 时编入解释器，v9 构建时从文件名取得相同的根保留名。修改内建实现须重新构建解释器，重新登记并编译相关产物。登记本身不会热替换解释器中的函数，也不会自动装载新的外部符号。

## 编译与装载

v9 接受固定数量的 int64 输入和至少一个普通 int64 写参。每个局部变量只能写一次，每个写参必须恰好赋值一次。读取限于输入参数、已定义的局部变量和 int64 常量。v9 递归展开满足相同约束的 rwfunc，直接处理 `_copy`、`_add`、`_sub`、`_mul` 和 `_return`，其余计算按上述源码规则判定。加减乘按模 2⁶⁴ 回绕。

`score` 展开 `affine` 后只剩乘、加、乘。`runtimec3` 只访问 KVSpace。它不写终端，`_println` 没有装载时返回 `-ENOENT`。v9 拒绝整段编译含 `_println` 的 `report`，错误定位到 `/lib/observed/.text/[2,0]`。分支、循环和递归由解释器执行，v9 仍拒绝整段融合。`inplace`、容器和依赖容器遍历的 `for` 仍未接入此解释接口。

编译 `/lib/math/score` 得到 `/rwkernel/llvm/math/_score`。完整调用名是 `math/_score`。每个键保存一个本机产物，多指令集并存的命名仍待确定。

v9 用管道将 LLVM 中间表示交给 Clang，读取它输出的目标文件，按函数符号提取代码节。入口必须位于节首，代码节中不能有重定位项。这样能在发布前拒绝依赖其他节或外部符号的代码。当前关闭了将相邻标量运算合为向量的优化，因为它可能把常量移到独立的数据节。

```text
KVSpace XValue
  head    16 bytes   bodylen:u64 | attrslen:u16 | padding:6
  body    N bytes    native instructions
  attrs              langtype | architecture | argument counts | source ctimes
```

`bodylen` 即代码长度。第一个字节是入口，机器码不含地址或自定义文件头。按属性编号升序列出编码。

| 属性编号 | 内容 |
| --- | --- |
| 1 | `[N]uint8`，N 为机器码字节数 |
| 3 | 目标架构 `aarch64` 或 `x86_64`，无结尾零字节 |
| 4 | 两个小端 uint16，依次为每组输入和输出的槽数 |
| 5 | 每个来源的 64 位小端 `ctime` 和以零字节结束的 UTF-8 相对路径，如 `score` 或 `_neg/.implementation/c`，相对根为 `/lib/`。入口排在最前，重复展开只记录一次 |

每条属性使用 KVSpace 的一字节标签和两字节长度。属性区总长度超过 65535 字节时，v9 在发布前拒绝编译产物。统一的 C 入口为

```c
void _score(const uint64_t *reads, uint64_t *writes);
```

每个槽保存一个 int64 的 64 位位模式。第 i 个读参对应 `reads[i-1]`，第 i 个写参对应 `writes[i-1]`。顺序由形参列号决定，与赋值先后无关。调用方可以用 `_` 丢弃某个结果。解释器在 `_return` 时确认全部写参已赋值，成功后才写回调用方。失败时保留原输出。入口地址只存在于当前进程。

## 入口与有效期

1. 调用方用 KVSpace 连接初始化 `KVLangRuntime`，其余字段置零。仅装载可信的本机产物。调用方须确保读取定义、核对时间及装载期间，其他写入者不会同时改写所读数据。
2. `interpretrwfunc` 逐行解释普通调用。`launchrwkernel` 首次调用编译入口时自动从 KVSpace 装载，也可提前用 `loadrwkernel` 指定产物键。重复装载有效入口返回 `-EEXIST`。
3. 装载时校验类型、架构、参数数量及来源。机器码复制一次，写入进程私有的匿名页，刷新指令缓存后切为只读可执行。入口按 16 字节对齐，多个入口共用一页。KVSpace 数据页权限不变。
4. 每次调用核对入口、展开函数和融合实现的 `‥ctime`。来源变化时移除旧入口，按同名键装载新产物。产物过期返回 `-ESTALE`，缺少产物返回 `-ENOENT`，参数数量不符返回 `-EINVAL`。这些错误都发生在写回之前。页上最后一个入口移除时回收整页。
5. `launchrwkernelbatch` 把多行独立参数作为一次调用。每行按形参顺序连续存放，行数须为正，多行时读写区域不能重叠。批首只绑定一次，随后逐行通过同一函数指针执行，直接写入调用方数组。批内不再读取机器码、复制指令或切换内存权限。入口绑定后发生的定义变更在下一次调用时检查。单行调用等价于行数为 1。
6. 同一实例的装载、执行机器码和卸载互斥，冲突返回 `-EBUSY`。调用方须等整批返回后再读取输出。停止使用时先 `unloadrwkernels`，再 `kvspaceClose`。卸载后再次调用会重新装载。

## 本地 C 验收

在仓库根目录执行。先把 `KVSPACE_SRC` 设为 KVSpace 源码目录。实验输入和 C 驱动保存在本地忽略的 `workspace/676/`。

```sh
make layout runtimec3 KVSPACE_SRC="$KVSPACE_SRC"
cargo build --manifest-path v9/Cargo.toml
cc -std=c11 -O3 -Iruntimec3/include -I"$KVSPACE_SRC/include" \
  workspace/676/launchrwkernel.c -Llib -lruntimec3 -lkvspace \
  -Wl,-rpath,"$PWD/lib" -o build/runtimec3/launchrwkernel
store="shm://$(mktemp -d)/library"
bin/kvlanglayout workspace/676/score.kv "$store"
build/runtimec3/launchrwkernel "$store"
v9/target/debug/v9 emit "$store" /lib/score llvm
v9/target/debug/v9 compile "$store" /lib/affine
v9/target/debug/v9 compile "$store" /lib/score
v9/target/debug/v9 compile "$store" /lib/sum_difference
v9/target/debug/v9 compile "$store" /lib/combine
build/runtimec3/launchrwkernel "$store" --compiled
```

输入 `(3,4,5)` 时，纯解释 `score` 执行 `_mul → _add → _mul`，部分融合 `partial` 执行 `_affine → _mul`，完整融合 `full` 执行 `_score`。三者及直接调用 `launchrwkernel` 都得到 289。驱动另外检查了 `report` 缺少打印入口时不写回、重复装载、参数不符、批量结果和卸载后页的回收。

`combine(3,4)` 调用 `sum_difference`，先写和，再写积，按声明顺序返回 `(-7,7)`。`mixed` 仅编译内层，结果相同。`fused` 交换 `_combine` 的两个输出，得到 `(7,-7)`。`interrupted` 写入第一个结果后因找不到 `_missing` 而失败，调用方的两个输出都保持原值。Python 脚本可在宿主侧记录打印并对照结果。只编译 `affine` 时，`report(3,4,5)` 在脚本中的返回值和打印记录都是 17。
