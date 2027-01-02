# 从普通函数到 CPU 读写码

[核心律法](../../stdlib/kvlang/spec/corespec.txt) 定义语言语义。本文记录当前 kvlanglayout、rwkernellayout、v9 和 runtimec3 如何通过同一个 KVSpace 交换程序、编译产物和执行状态。

## 先跑一次完整调用

在仓库根目录构建好 `bin/kvlanglayout`、`bin/rwkernellayout`、`bin/v9`、`bin/kvlang` 和 `bin/kvspace`，用一个临时 KVSpace 观察编译前后的同一调用。

```sh
set -eu
work=$(mktemp -d)
store="shm://$work/library"
bin/rwkernellayout "$store" clang rwkernel/_max.c rwkernel/stdio/_write.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/kvlanglayout /dev/stdin "$store" <<'KV'
lib math/ {
    def positive_part(*int64 #value) -> (*int64 #result) {
        *result = _max(*value, 0)
    }
}
def test() -> () {
    a:int64 = math/positive_part(-3)
    b:int64 = math/positive_part(7)
    println(a, b)
}
KV
bin/kvlang run "$store" /lib/test
bin/v9 check "$store" /lib/math/positive_part -Rpass=fusion
bin/v9 compile "$store" /lib/math/positive_part --no-publish
bin/v9 compile "$store" /lib/math/positive_part
bin/kvlang run "$store" /lib/test
KVSPACE="$store" bin/kvspace tree /lib/math/
```

两次标准输出均为 `0 7`。调用处始终写 `math/positive_part`。第一次解释其函数体，第二次发射已发布的 `math/_positive_part`。单独编译 `_max` 并非前置条件。v9 能从 KVSpace 取得它的 C 实现并内联。

`println` 是标准库的变参普通函数。v9 遇到变参调用时结束当前融合区，调用后的计算可独立融合。runtimec3 把变参数量保存在栈帧中，按原键向 `stdio/_write` 转发各读槽。宿主按每个键的具体类型完成格式化后才开始输出。

`check` 分析可编译性。`compile --no-publish` 运行编译流程，保留空间中已有的产物。`compile` 默认发布。以下命令沿用上面的连接。

```sh
bin/v9 emit "$store" /lib/math/positive_part llvm
bin/v9 check "$store" /lib/ --statistics -fdiagnostics-format=json
KVSPACE="$store" bin/kvspace tree /lib/_max/
KVSPACE="$store" bin/kvspace tree /lib/math/_positive_part/
```

`bin/v9 compile "$store" /lib/` 扫描普通函数的 `.src` 和读写码中匹配本机架构的 `.implementation/<架构>/c/target`。只登记其他语言的读写码不计入 CPU 编译统计。显式指定这类读写码时，v9 报告缺少 C 实现。只需加速普通函数时，执行 `bin/v9 compile "$store" /lib/ --rwfunc-only`。目录级 `check` 也接受这个选项。v9 仍从 KVSpace 读取调用链上的 C 源码参与融合。上例可以生成 `math/_positive_part`，同时保留 `_max` 的源码，跳过它的独立发布。仍需单独调用的外语读写码要有可用的宿主实现或另外发布的产物。

## 在 C 进程内编译

`make runtimec3` 同时构建 `bin/v9` 和 `lib/libv9.so`，macOS 上动态库名为 `libv9.dylib`。两种入口共用编译、校验和发布逻辑。runtimec3 直接链接 libv9，进程启动时一并加载 LLVM 和 Clang。

已有 [LayoutLibrary](../../kvlanglayout/include/kvlang/layout.h) 的调用方可以直接借用连接。下面的函数将上例的编译产物发布到同一个 KVSpace。

```c
#include <kvlang/layout.h>
#include <kvlang/v9.h>

int compile_positive_part(LayoutLibrary *library) {
    KVLangV9Compiler compiler = {.library = library};
    return kvlangV9Compile(&compiler, "/lib/math/positive_part", 0, 0);
}
```

调用方用 `kvlangLayoutOpenLibrary(connection, &runtime.kvspace)` 打开一次连接，结束时用 `kvlangLayoutCloseLibrary(library)` 关闭一次。编译只在调用期间借用连接。`artifact` 回调逐个接收已发布或已复用的产物路径，`diagnostic` 回调接收等级、代码、位置和消息。两个回调均可省略，传入的字符串只在回调期间有效。

第三个参数为 0 时，v9 尝试编译整个函数，必要时提取可融合的区域。正数指定循环入口行。第四个参数为预期的 `ctime`，0 表示直接使用当前定义。返回 0 表示成功，`-ENOTSUP` 表示无法融合，`-ESTALE` 表示定义已变更。其他负值表示编译或发布失败。

`kvlang run` 和 `kvlang resume` 默认复用有效产物。启用 `--hot=N` 后，宿主按函数名、`ctime` 和循环入口行计数。第 N 次回跳时，runtimec3 通过 `compilevthreadloop` 直接调用 [kvlangV9Compile](../include/kvlang/v9.h)。成功后从原循环入口发射。只有 `-ENOTSUP` 允许继续解释，其他错误返回调用方。

## 定义与实现

两类定义都用 `def`。完整调用名去掉了 `/lib/`，末段以 `_` 开头的名称属于读写码。单独的 `_` 只占可选实参位。下表按完整键名升序排列。

| KVSpace 键或目录 | 作用 |
| --- | --- |
| `/lib/_max` | 手写读写码的参数数量与定义身份 |
| `/lib/_max/.implementation/cpu/c/` | 编译器、来源、调度类别、实现时间。目标键的属性记录源码摘要 |
| `/lib/_max/.param/[0,-1]` | 第一个读参的类型、别名和权限 |
| `/lib/_max/.src/cpu/c/max.c` | 主文件的原始 C 源码，同语言的头文件按相对路径保存 |
| `/lib/math/_positive_part` | 编译入口的参数数量及来源 `math/positive_part` |
| `/lib/math/_positive_part/.isa` | 发布时写入的执行架构，如 `cpu/arm/aarch64` 或 `cpu/x86/x86_64` |
| `/lib/math/_positive_part/.param/[0,1]` | 编译后第一个写参 `int64 #result` |
| `/lib/math/_positive_part/cpu/aarch64` | AArch64 机器码及装载属性 |
| `/lib/math/positive_part/.param/[0,1]` | 原普通函数的第一个写参 `*int64 #result` |
| `/lib/math/positive_part/.src` | 从 `def` 到配对右花括号的原始 UTF-8 字节 |
| `/lib/math/positive_part/.text/[0,0]` | 读写数量和变长标志 |
| `/lib/math/positive_part/.text/[1,0]` | 指令头和完整调用名 `_max` |
| `/lib/math/positive_part/‥ctime` | 普通函数的定义时间 |

`.param/`、`.text/`、线程实参和栈帧参数的坐标都用一个 `[2]int32` 路径段，按行、列排列。表中 `[0,-1]` 是显示形式，严格文本写作 `@[2]int32:0,-1`。直接把 `[0,-1]` 传给 KVSpace 会访问同名字符串键。

指令引用参数时，操作数头的前 4 字节按小端存有符号列号，第 5 字节为 `0x08`。`isnullptr` 仅读取此头。解引用时，头后接 `*`、成员路径和可选的零字节分隔类型。解释器用列号直接访问本帧的 `[0,列号]`。

`.param/` 是签名依据。每位的值体由一字节标志、类型、零字节和别名组成。按需还原签名，不另存 `.def`。布局纯源码时不写 `.isa`。编译普通函数时只去掉形参类型的最外层 `*`，保留所有位置、别名、`optional` 和读写标记。读侧支持 `r`、`R`，写侧支持 `w`、`W`、`rw`、`rW`、`Rw`、`RW`。

指令第零列先存两个小端 16 位读写数量和一个标志字节，正行再接完整调用名。第 i 个读参用负列，写参用正列。第零行是定义，正行是实际指令。kvlanglayout 为顶层语句生成的初始化入口没有虚构的 `.src`。

## 编译器能证明什么

1. v9 读取普通函数及每个被展开函数的 `.src`，通过 `kvlangLayoutVisitSource` 复用解析和类型检查。核对 `.param` 的类型、别名和标志，以及 `.text/[0,0]` 的数量。需要从解释行切入或恢复的位置还要核对解释指令和操作数。
2. 控制流和基础运算有直接的编译语义。v9 核对登记的实现身份。手写 C 由 Clang 的 C++ 接口从虚拟文件系统读取源文件、头文件和编译器提供的头文件。普通函数的程序输入、C 实现来源和编译产物都经过 KVSpace。
3. 整函数可编译时，调用名末段加一个 `_`。独立手写的同名读写码与编译产物冲突时拒绝登记。局部融合在原函数下按 `.region/<入口行>/cpu/<架构末段>` 发布，保留解释入口。
4. 局部标量的读取与普通写参的写入先按控制流检查。遇到分支合流，v9 让 LLVM 消去不可达的未赋值路径，再用 Clang 的布尔求解器检查剩余路径的支配条件。仍不能证明时，读取诊断定位到具体读槽，缺少写入的诊断定位到写参定义。
5. LLVM 的支配树、后支配树和循环分析用于确定区域边界。优化采用 O3 流程，当前关闭循环向量化和相邻标量向量化。无法证明别名、读写、错误位置或外部交互等价的部分保留解释或原调度。

`/lib/model/_forward` 是整函数入口，`/lib/model/_forward/` 是组。仅登记 `model/_forward/_linear` 时，组可寻址，整函数入口仍不存在。子算子的参数只写入 `/lib/model/_forward/_linear/.param/`。重新布局 `model/forward` 会撤销旧的整函数入口，子算子按各自的源码依赖判断是否有效。

例如 `prime_sieve` 可以整函数发布并展开 `advance_candidate`。`--loop=4` 显式选择该示例的第 4 行循环。行号取决于具体源码，先用 `check` 和 `-Rpass-missed=fusion` 核对。定长数组绑定原键并逐维检查下标，UTF-32 文本按码点索引，整数 map 在已绑定的目录锚点下按整数段查找。整数 65 和文本 `"65"` 的路径段不能互换。

结构体按具体原型绑定原组。v9 将字段路径编码进读写码，同一组的多个字段共用一个参数位。循环可通过读写同一键更新组内整数 map。组的成员又被单独传入且任一侧可写时，runtimec3 按原指令顺序解释执行，避免提前读取后续会变化的键。未分配的 map 也保留解释，空循环无需取值。

`--statistics` 只向本次命令的标准错误输出统计。`-Rpass=fusion` 报告已融合位置，`-Rpass-missed=fusion` 给出未融合位置，`-Werror` 可让警告阻止编译。目录检查分别统计整函数、区域、独立计算、槽位和宿主调度、编译阻塞及硬错误。请分别检查进程退出码和实际发布键。

## C 实现和签名

独立 C 文件首行写 `def` 签名，默认架构为 `cpu`。源文件 `rwkernel/_max.c` 声明 `def _max(int64 #left, int64 #right) -> (int64 #result)`，实现符号为 `rwkernel_max`。同一调用名先按目标架构的完整路径段取最长匹配，再检查实现语言与调度类别。若读写码已绑定其他设备，v9 保留调用边界。当前编译链覆盖 C 源码，尚未把任意共享库或静态库的函数路径当作可调用入口。

| 调度类别，按名称升序 | 处理方式 |
| --- | --- |
| `compute` | 定长读参、单一写位的 C 计算入口可独立编译。融合时按调用点实际类型特化，联合结果须证明类型。数学库调用需要在显式绑定清单内 |
| `host` | 计时、终端、文件、网络、进程等交给宿主，等待期间保留虚拟线程的当前位置 |
| `slot` | 由运行时绑定 KVSpace 键，按实际类型访问槽位。只有已证明等价的特定操作可以进入编译区 |

声明中的 `|` 按每个参数位独立列举类型。实际类型由读写码判断。整数与浮点数之间的转换须显式调用 `_int64` 或 `_float64`。固定整数入口用 `uint64_t` 传递位模式，浮点入口用 `double`，联合位使用 `RWKernelArgument`。C 计算返回字符串引用时，类型和引用须同时匹配一个已绑定的字符串输入。创建新字符串应使用槽位实现。

`string/_cmp` 和 `string/_find` 的两个 UTF-32 输入只读。v9 验证 KVSpace 中的 C 实现与构建时登记的源码一致，再由 Clang 内联原文件中的计算函数。解释和融合共享比较、查找逻辑。只读字符串用数据地址和字节数传递。空串长度为零，仍表示已绑定。`string/_slice` 按码点检查半开区间 `[start,end)`，局部切片复用原数据。融合的子调用可以把切片或复制结果传给普通写参。runtimec3 在原数据有效期内将内容写入调用者的原键，失败时也保留已完成的写入。持有局部切片且需要跨进程挂起的递归保留解释执行。

## 发射、写入和恢复

解释器按 `.text/` 执行。虚拟线程 42 的第二帧位于 `/vthread/@uint64:42/@uint32:2/`。线程的 `‥pc`、帧内的 `‥callpc` 和 `‥returnpc` 分别记录当前、调用与返回位置，类型均为 `[2]uint32`，依次存放帧号和行号。帧内的 `‥lib` 指向原定义，线程的 `‥status` 保存运行状态。局部变量名形成叶子键，形参别名只指称参数位。

- 子帧 `[0,-1]` 和 `[0,1]` 保存调用者原键的二进制路径。逐层转交保留路径。读写码由运行时绑定目标键，无需解引用 KVLang 指针。原生入口中的标量、引用或临时视图仅在本次发射中有效。
- 未绑定的 `optional` 位编码长度为零。`isnullptr(p)` 检查参数位本身。空串、零值与根路径 `/` 都可以是已绑定状态。解引用未绑定参数产生 `unbound-parameter`。
- 已绑定的 `W`、`rW`、`RW` 在每条正常返回路径都必须写入，缺写错误指向对应的 `.param/[0,i]`。`w`、`rw`、`Rw` 允许零次写入。`R` 包含写入后的读取，单凭标记无法判定是否依赖入口旧值。执行失败必须保留此前已经完成的写入。
- 可复用的直接尾调用保留当前帧。非尾递归只在能保存延续位置和活跃值时编译。原版双递归 `fib` 需要保留未完成的调用。可暂停的编译入口把恢复状态放回 KVSpace。递归读取字符串、数组、map 和结构体时，每次自调用须在原参数位传递原键。暂停帧只保存标量、绑定状态和成员索引，恢复时按原键重新绑定，进程地址不写入帧。
- `bin/kvlang run "$store" /lib/test` 创建虚拟线程。运行中或等待宿主时可以用 `bin/kvlang resume "$store" "$vid"` 接续。失败位置由 `‥error` 和 `vthreaderrorlocation` 提供。宿主负责处理外部请求。

## 同一调用名的多个架构

`/lib/math/_sum/cpu/x86_64` 和 `/lib/math/_sum/gpu/sm_75` 可以同时存在。短路径只保留设备类别和架构末段。发布者先写入产物，再用 `/lib/math/_sum/.isa` 选定完整架构。runtimec3 核对该值、产物的属性 3 和实际设备，三者一致才发射。切换目标或重新发布后，下一次调用重新装载。v9 拒绝覆盖短路径相同、完整架构不同的产物。

局部融合以普通函数和入口行定位。例如 `/lib/math/foo/.region/3/cpu/aarch64` 的选择键是 `/lib/math/foo/.region/3/.isa`。同一命名规则可表达 `/lib/math/foo/.region/3/gpu/sm_75`。v9 只编译 CPU 代码。具有 `on gpu/nvidia` 约束的普通函数可由 [TVM 实验编译器](../../workspace/676/tvm/README.md#on) 发布整个函数的 CUDA 读写码。

### 在 NVIDIA GPU 上验证

在装有 NVIDIA GPU 的 Linux 主机上，准备 CUDA Toolkit 12.8 或更高版本。驱动须提供 CUDA 13.2 的 `cuKernelGetParamCount`，以便装载时核对设备入口的参数个数。默认构建只启用 CPU。

```sh
make runtimec3 KVLANG_CUDA=ON
cmake --build build/runtimec3 --target test_cuda
ctest --test-dir build/runtimec3 -R '^cuda$' --output-on-failure
```

[测试](../../runtimec3/rwkernellaunch/tests/cuda.cu) 用 `nvcc --cubin` 编译手写的 `_sum`。测试宿主把设备二进制、签名和来源时间写入 KVSpace，再将 `.isa` 设为设备的完整架构。RTX 2060 对应 `gpu/nvidia/sm_75`。同一段 KVLang 代码调用 `math/_sum`，切换选择键即可验证两种实现。

[CUDA 发射器](../../runtimec3/rwkernellaunch/gpu/cuda.c) 直接从 KVSpace 取出设备二进制，用 `cudaLibraryLoadData` 装载，按调用名末段查找符号。它核对 `.param/` 和属性 4 的定长标量签名。设备入口的三个参数依次是读区地址、写区地址和 64 位行数。每行按参数顺序连续存放，每槽 64 位。发射器复用已装载的程序和设备缓冲区，每次发射仍需传入读区并取回写区。可选参数、原地写入和调用帧绑定均未开放。

## CPU 二进制体与装载

发布值的 16 字节头属于 KVSpace。值体从机器指令入口开始，必要时附带已解析的只读常量。x86-64 支持解析已识别的本地常量池引用。无法解析的重定位禁止发布。机器码的元信息保存在值属性中。

| 属性编号升序 | 内容 |
| --- | --- |
| 1 | 原生字节数组类型 `[N]uint8` |
| 3 | 完整目标架构路径 |
| 4 | 读写数量、可能失败（1）、递归（4）、绑定调用帧并报告写入（8）、各位置的机器调用类型 |
| 5 | 依赖的 64 位时间和以零字节结束的相对名称，根为 `/lib/` |
| 6 | 可复用栈帧的自尾调用行号 |
| 7 | 区域默认出口、恢复槽数量、各槽的二进制相对路径及类型 |
| 8 | 数学函数绑定名称，按调用表顺序排列 |
| 9 | 本次发布的纳秒时间 |
| 10 | 两个 `uint16`，依次为每帧字数和估计初始递归深度所用的读参序号。序号从 1 开始，0 表示无提示 |
| 13 | 供 v9 判断能否复用的 SHA-256 摘要，覆盖编译器、架构、依赖、入口和发布内容 |

`kvlanglayout` 重载相同定义时保留 `‥ctime`。`v9 compile` 先分析当前源码，逐个核对整函数、C 实现和融合区域的摘要。命中时跳过机器码生成和发布，`--statistics` 用 `reused` 统计复用的入口数。生成机器码时触发警告的入口不保留摘要，以便再次报告诊断。`check`、`emit` 和 `compile --no-publish` 不复用发布结果。runtimec3 发射时不计算此摘要。

若每个自调用都在同一必选整数读参上减去正整数常量，v9 可用该读参提示初始栈容量。运行时保持原有深度上限。预留位置用尽时，在原键扩大栈并继续执行。用户请求在下次调用处暂停时，继续由宿主恢复。

首次装载时，runtimec3 核对架构和来源，将机器码放入可执行页。后续调用复用入口，并检查发布身份和依赖有效性。普通函数的非默认架构要求保存在 `.target`。缺少有效的整函数入口时，默认 CPU 函数可解释执行，非默认目标则报错。显式的读写码调用缺少实现时返回错误。类型、权限和名称冲突不会触发解释重试。

v9 的整函数入口接收读槽、写槽、类型标签、数学函数表、执行状态、错误栈收集器和映像末尾地址。字段的二进制相对路径和需要寻址的 UTF-32 字面量按内容去重，紧跟机器码存放，运行时从映像末尾按固定偏移读取。执行状态携带递归现场或失败位置。直接调用读写码和局部融合不收集普通函数栈。

编译后的普通函数发生错误时，v9 提供每层的停留行、已写局部键和实际访问的成员索引。runtimec3 按原调用槽重建绑定和 `‥pc`，保留已写出的值，不重放指令。可能失败的递归还需保留出错时可见的局部键。错误栈最多显示剩余物理栈容量内的调用，`‥error` 记录实际失败位置。C 调用方使用 [kvlang_runtime.h](../../runtimec3/include/kvlang_runtime.h) 提供的接口。

- `launchrwkerneltyped` 携带实际类型。联合签名如 `_div` 需要类型标签。无标签的 `launchrwkernel` 和 `launchrwkernelbatch` 只适合无需动态类型信息的固定标量入口。
- 含视图的入口由运行时经原键绑定，不把裸进程地址当作调用方的 KVSpace 键。机器入口的标志和标签定义在 [rwkernel_argument.h](../../rwkernel/rwkernel_argument.h)。
- 结构体字段直接绑定原键。标量、UTF-32 字符串、数值数组、整数键整数值 map 和嵌套结构体按原组锚点读取。形如 `(*p)/x = (*p)/x + *dx` 的表达式先写临时结果，再更新原字段。
- 融合循环可原地更新结构体写参中的数值数组，例如 `(*weights)/hidden_weight[row,column]`。按字段类型逐维检查下标，出错时保留已完成的更新并报告失败指令。
- `[3]int64` 可以绑定 `[]int64` 和 `[+]int64`，`[2,3]int64` 只能绑定两者中的 `[+]int64`。runtimec3 每次发射前核对形状与字节数，绑定原值体地址、元素个数、维数和各轴长度。机器码按行优先顺序寻址，`[+]` 每次按当前形状检查下标。原地变形后复用同一入口。`ndarray/_shape` 生成的只读局部向量可直接引用原数组的轴长度。在递归挂起、融合段退出或发生错误时，保存已经读取的维数和各轴长度。恢复后局部形状保留读取时的值，再次读取原键则使用当前形状。写参路径已绑定但数组尚未分配时，第一次实际访问才会报错。
- 循环中存在可连续执行并回到循环头的路径时，v9 可在宿主调用前结束融合段。`v9 check` 按行号升序列出出口。机器入口返回 0 时使用默认出口，正数指定恢复解释的行号。runtimec3 在该行执行宿主调用，再次到达循环头时可重新进入融合段。
- 融合段退出时写回本次执行过的局部赋值。之后的解释指令若失败，`kvlang/_printstack` 仍能显示此前循环的下标、条件、临时值和整数成员路径。直接通过 C 接口发射时无需提供额外的局部值参数。
- `interpretrwfunc` 同步解释标量入口，返回前提取已完成的结果后清理线程。若需保留现场，使用 `createvthread`、`stepvthread` 或 `runvthread`，最后调用 `destroyvthread`。
- `loadrwkernel` 可提前装载。调用 `unloadrwkernels` 释放进程内的机器码页，再关闭 KVSpace 连接。卸载不会删除已发布的程序。
