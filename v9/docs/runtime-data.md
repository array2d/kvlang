# 从 rwfunc 到 CPU rwkernel

`layout` 把源码写入 KVSpace。runtimec3 解释 `/lib` 中的 rwfunc，v9 从同一份数据生成 LLVM 中间表示，再交给 Clang 编译。两者都只读函数的 `.text` 和 `.param`。`.src` 用于回看源码。

## 函数与调用点

以 `score(value, scale, bias)` 为例，layout 写入以下槽位。表格按执行行号升序排列。

| 键 | langtype | body |
| --- | --- | --- |
| `/lib/score/.text/[0,0]` | `rwfunc` | 读 3，写 1，定长 |
| `/lib/score/.text/[1,0]` | `rwfunc` | 读 3，写 1，定长，目标 `/lib/affine` |
| `/lib/score/.text/[2,0]` | `rwkernel` | 读 2，写 1，定长，目标 `_mul` |
| `/lib/score/.text/[3,0]` | `rwkernel` | 读 0，写 0，定长，目标 `_return` |

每行第零列的前五字节依次为两个小端 uint16 读写数量及一个 uint8 变长标志。指令行在其后存放目标名的 UTF-8 字节。第 i 个输入在负列，第 i 个输出在正列，i 从 1 开始。参数类型取自 `/lib/score/.param/[0,±i]`。参数和局部变量在当前调用帧中绑定。解释器遇到 rwfunc 调用时新建帧，遇到 `_return` 时把结果交给调用方。

## 编译与装载

v9 接受固定数量的 int64 输入和至少一个普通 int64 写参。每个局部变量只能写一次，每个写参必须恰好赋值一次。读取限于输入参数、已定义的局部变量和 int64 常量。v9 递归展开满足相同约束的 rwfunc，允许 `_copy`、`_add`、`_sub`、`_mul` 和 `_return`。加减乘按模 2⁶⁴ 回绕。

`score` 展开 `affine` 后只剩乘、加、乘。含 `_println` 的 `report` 可以解释执行，v9 会拒绝整段编译，错误定位到 `/lib/observed/.text/[2,0]`。分支、循环、递归、`inplace` 和容器操作都尚未接入这版实验。

编译 `/lib/math/score` 得到 `/rwkernel/llvm/math/_score`。最后一段是导出符号，包路径属于逻辑名。这个键一次保存一个本机镜像，尚未定义多种指令集的并存方式。

```text
KVSpace XValue
  head    16 bytes   bodylen:u64 | attrslen:u16 | padding:6
  body    N bytes    Mach-O 动态库或 ELF 共享对象
  attrs              langtype = [N]uint8
```

镜像导出两个符号。只读数据 `kvlang_parameters` 是两个 uint16，依次为读数量和写数量。函数 `_score` 使用统一的 C 调用约定。

```c
void _score(const uint64_t *reads, uint64_t *writes);
```

每个槽保存一个 int64 的 64 位位模式。第 i 个读参对应 `reads[i-1]`，第 i 个写参对应 `writes[i-1]`。顺序由形参列号决定，与赋值先后无关。调用方可以用 `_` 丢弃某个结果。解释器在 `_return` 时确认全部写参已赋值，成功后才写回调用方。失败时保留原输出，已经发生的打印等外部效果无法撤销。KVSpace 保存可重定位的库文件字节。模块句柄和入口地址只存在于加载它的进程内。

1. 调用方以连接句柄初始化 `KVLangRuntime`，其余字段置零。实验期间保持函数库和镜像不变，只装载可信的本机代码。
2. `loadrwkernel` 从 KVSpace 读取指定镜像，经临时文件交给系统动态装载器，装载后移除该文件。读取签名和入口，注册完整逻辑名。重复注册返回 `-EEXIST`。
3. `interpretrwfunc` 按槽位类型逐行执行。普通调用 `affine()` 保持解释执行。显式调用 `_affine()` 和内建算术都经 `launchrwkernel` 查找入口、核对读写数量和传入数据。缺少入口返回 `-ENOENT`，数量不符返回 `-EINVAL`。
4. 全部调用结束后先 `unloadrwkernels`，再 `kvspaceClose`。重新布局后需要重新编译和装载关联的融合结果。实验没有自动失效或热更新机制。

## 本地 C 验收

在仓库根目录执行。先把 `KVSPACE_SRC` 设为 KVSpace 源码目录。实验输入和 C 驱动保存在本地忽略的 `workspace/676/`。

```sh
make layout runtimec3 KVSPACE_SRC="$KVSPACE_SRC"
cargo build --manifest-path v9/Cargo.toml
cc -std=c11 -O2 -Iruntimec3/include -I"$KVSPACE_SRC/include" \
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

输入 `(3,4,5)` 时，纯解释 `score` 执行 `_mul → _add → _mul`，部分融合 `partial` 执行 `_affine → _mul`，完整融合 `full` 执行 `_score`。三者及直接调用 `launchrwkernel` 都得到 289。驱动另外检查了 `report` 的返回值 17、缺少入口、重复装载、参数不符和卸载后调用。

`combine(3,4)` 调用 `sum_difference`，先写和，再写积，按声明顺序返回 `(-7,7)`。`mixed` 仅编译内层，结果相同。`fused` 交换 `_combine` 的两个输出，得到 `(7,-7)`。`interrupted` 写入第一个结果后因找不到 `_missing` 而失败，调用方的两个输出都保持原值。Python 脚本可独立核对返回值与打印记录。
