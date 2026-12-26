# 从 rwfunc 到 CPU rwkernel

layout 把每个显式声明的 rwfunc 从 `rwfunc` 关键字到配对的 `}` 按原始 UTF-8 字节写入 `/lib/foo/.src`。函数内部的空白、换行、注释、运算符和数组下标写法都保留。库路径由键确定。顶层语句和库初始化语句自动生成的 `init` 只有解释用的布局，不生成虚构的函数源码。显式声明的 `rwfunc init` 与其他函数相同。

runtimec3 按 `.text` 解释执行。v9 对入口及每个展开的 rwfunc 先读取 KVSpace 中的 `.src`，通过 `kvlangLayoutVisitSource` 调用 layout 的解析、类型分析和指令生成逻辑。两者共用同一连接读取已登记的读写码签名，嵌套调用的临时槽类型也由签名决定。源码没有对应的函数声明时，编译停止。v9 核对 `.text/[0,0]` 的签名计数和 `.param` 的参数类型。普通整函数编译不读取解释指令正文。C 实现使用完整读写码名加后缀，如 `/lib/math/_sqrt.src`。

KVLang 层的 rwkernel 输入和输出都是 KVSpace 键。同一键同时读写时只声明一次 `inplace` 写参。执行期间，运行时把键绑定到值或地址。v9 记录入口、所有展开函数和参与融合的实现各自的 `‥ctime`。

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

`interpretrwfunc` 同步执行普通标量参数。每个参数占一个 64 位槽。整数为 `int64`，布尔值为 0 或 1，浮点数学输入输出为 `float64` 位模式。

每个虚拟线程的执行状态都保存在 KVSpace。`/vthread/‥nextvid` 按共享空间分配虚拟线程编号。线程和栈帧使用整数目录段，二维参数坐标保留方括号。例如线程 42 在 `distance` 第一行调用 `absolute`，子帧正在执行第二行。

```text
/vthread/@uint64:42/
    ‥status          running
    ‥pc              [2,2]
    @uint32:1/
        ‥lib         /lib/distance
        [0,-1]       -27
        [0,-2]       5
    @uint32:2/
        ‥lib         /lib/absolute
        ‥callpc      [1,1]
        ‥returnpc    [1,2]
        [0,-1]       → /vthread/@uint64:42/@uint32:1/[0,-1]
        [0,1]        27
```

`‥pc`、`‥callpc` 和 `‥returnpc` 都是 `[2]int32`，依次存栈帧编号和指令行号。`‥lib` 指向共享函数定义。子帧读参指向来源键，写参在当前帧暂存，返回时按调用指令写回。局部变量使用变量名作键，实际类型存在值的 `langtype` 属性中。

`createvthread` 创建根帧并返回编号。`stepvthread` 从 KVSpace 读取状态并执行一条指令，返回 0 表示可继续，1 表示根帧已完成，2 表示等待宿主，负值表示失败。`runvthread` 连续执行至完成、等待宿主或失败，普通函数调用优先使用有效机器码。`stepvthread` 和 `interpretrwfunc` 保持逐条解释，后者没有宿主调度器，遇到宿主请求返回 `-ENOTSUP`。失败时保留现场并把错误码写入 `‥error`。`readvthreadresults` 读取已完成的根帧结果，`destroyvthread` 删除整个线程子树。`interpretrwfunc` 将这些步骤封装为同步调用，成功和失败都会清理线程。

同一线程同一时刻由一个执行器推进。指令完成后可换进程，通过同一 KVSpace 和线程编号继续执行。一次读写码调用的临时实参和本机代码映射只在执行进程内使用。单条指令内部的多键写入没有事务保证，不能据此承诺任意时刻崩溃后的恢复。

- 从 `.text/[1,0]` 开始，普通指令完成后进入下一行。
- `_goto` 读取第一个参数中的目标行号。`_branch` 要求第一个参数为布尔值，真时跳到第二个参数指定的行，假时跳到第三个。跳转直接设置当前行号。layout 将 `while`、`break` 和 `continue` 转成这两种指令。
- 调用 rwfunc 时，父帧停在调用行，子帧独立保存行号、局部变量和结果。`_return` 核对全部结果后，按调用行的写槽顺序回传，父帧推进一行。根帧返回前不写调用方的结果数组。
- 同一个解释循环处理直接和间接递归。同时占用的帧最多 256 个，包含根帧。超限返回 `-EOVERFLOW`。
- `_goto`、`_branch`、`_return` 是控制流保留的根名称。包内同名入口仍按完整调用名分派。

整数除法向零截断，余数与被除数同号。最小有符号整数除以 −1 时结果按 64 位回绕，余数为零。除数为零时在写出整批结果前返回 `-EDOM`。移位量取低 6 位，右移保留符号。

## 形参与实参

每个 `def rwkernel` 独立定义各位置允许的类型。`float64` 只接受浮点实参，`int64|float64` 接受两种实参，`|` 不要求不同参数选中同一个成员。`_sqrt(144.0)` 合法，`_sqrt(144)` 和 `_pow(2.0, 5)` 均非法。layout 在确定最终指令名后检查本次源码或 KVSpace 中已有的声明。缺少声明时仍可生成指令，执行或融合前还要核对实际签名。

解释器调用 `launchrwkerneltyped` 时传入 `read_count + write_count` 字节的 `types` 数组。前段逐个给出输入的实际类型，成功后后段收到输出的实际类型。`rwkernel_argument.h` 中 `RWKERNEL_INT64`、`RWKERNEL_BOOL`、`RWKERNEL_FLOAT64` 分别为 1、2、4。字符串按编码区分，`RWKERNEL_UTF32`、`RWKERNEL_UTF8`、`RWKERNEL_ASCII` 分别为 8、64、128。字符串槽保存当前 KVSpace 的值偏移量。只有形参可以用按位或表示多个允许类型。每个实参只能带一种类型。

联合参数的 C 入口接收 `RWKernelArgument`，其中 `bits` 保存原始位模式，`type` 标识本次调用的具体类型。`_eq` 和 `_neq` 的两个参数分别声明为 `int64|bool`，函数体规定类型不同的两个值不相等，因此 `_eq(1, true)` 得到 `false`。`_copy` 原样返回类型及位模式。`_add`、`_mul` 接收两个同类型的 `int64` 或 `float64`，混用会报错。显式数值转换使用 `_float64` 和 `_int64`。固定签名的原始 C 入口 `launchrwkernel` 和 `launchrwkernelbatch` 接收已按声明编码的位模式，无法识别宿主语言中的原始类型，遇到需要类型标签的联合入口会返回 `-EINVAL`。

## 从 rwkernel 源码继续融合

每份实现用函数名作文件名。例如 `rwkernel/_sqrt.c` 的首行是 `// def rwkernel _sqrt(float64 #value) -> (float64 #result)`，C 入口是 `double rwkernel_sqrt(double value)`。整数实现使用 `uint64_t` 传递位模式。layout 解析首行，并为同一读写码的所有实现核对签名。

```sh
bin/kvlanglayout rwkernel "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
```

使用 `rwkernel_slot.h` 的实现登记为 `slot`，按虚拟线程的输入和目标槽位执行。固定尺寸数组的元素为 `int64` 或 `float64`，按行优先排列，每一维独立检查边界。整数映射的键和值均为 `int64`。字符串按 UTF-32 码点计数和索引。v9 可以在循环中融合满足下述条件的连续数组操作，其余槽位操作由解释器执行。

v9 的程序输入和编译产物都在 KVSpace 中。C 源码键由完整名称直接加 `.src` 得到，保留库路径。以平方根为例，按键名升序列出。

| 键 | langtype | 内容 |
| --- | --- | --- |
| `/lib/_sqrt` | `def rwkernel` | 定长，读 1，写 1 |
| `/lib/_sqrt.src` | `[]char/utf8` | 唯一的 C 源码，含首行声明 |
| `/lib/_sqrt/.implementation/c/compiler` | `[]char/utf8` | `clang` |
| `/lib/_sqrt/.implementation/c/‥ctime` | `int64` | C 实现的变更时间 |
| `/lib/_sqrt/[0,±1]` | `def langtype` | 两个参数都是 `float64` |

使用 `#include "rwkernel_argument.h"` 的 C 实现由登记命令同时读取同目录头文件，并存入 `/lib/{名称}/.implementation/c/rwkernel_argument.h`。修改源码、所用头文件或编译器后重新登记会更新对应语言的变更时间。相同内容重复登记保持原值。GCC、Rust 和 CUDA 当前只验证登记。根目录中的 C 标量实现静态编入 runtimec3。修改这些文件后需要重建解释器、重新登记和编译相关产物。

融合进 rwfunc 时，优先使用 v9 的基础运算语义。其余读写码尝试从 KVSpace 提取可信、自包含的 C 源码，支持定长输入和一个具体类型的输出。输入可以逐个声明 `int64`、`float64`、`bool` 或它们的联合。v9 按调用点的实际类型组合分别生成 C 入口，给联合实参附上常量类型标签，由 Clang 内联函数体并消除已知分支。无法确定输出类型的普通 C 实现暂不融合。Clang 通过管道读入源码并返回 LLVM 中间表示。v9 只接收单函数的受限标量计算以及 LLVM 标记为可推测执行且不访问内存的内建调用。拒绝清单之外的外部函数、访存和未识别的操作。编译时使用 `-fno-math-errno`，数学接口只观察返回值。

高级数学函数没有 v9 专用指令。`_abs`、`_min`、`_max` 使用有符号整数语义。`_sqrt`、`_pow`、`_exp`、`_log` 调用 C 数学库，只接受 `float64` 参数。在 Apple ARM64 上，平方根和常量指数 2 的幂可以生成独立机器码。一般的幂、指数和对数可以在融合后通过数学函数表调用。

## 单独编译 C 计算读写码

`bin/v9 compile "$store" /lib/math/_cos` 读取 KVSpace 中已登记的 `/lib/math/_cos.src`、头文件、签名和实现时间，生成 `/rwkernel/llvm/math/_cos`。读写码须登记为 `compute` 并使用 Clang。输入定长，输出为一个标量。联合类型按声明生成掩码，调用时传入具体类型，联合输出类型由读写码给出。`slot` 和 `host` 沿用原调度。

独立计算读写码和融合产物均支持多个数学函数。优化后仍需调用的函数按首次使用顺序去重。v9 按 `rwkernel_argument.h` 中的清单检查函数名、参数数量和双精度签名。runtimec3 装载时从同一清单绑定进程内的函数指针。机器码和属性中都不保存进程地址。编译产物优先于静态计算实现，来源过期时显式调用报错，重新编译后生效。

## 编译与装载

v9 按源码经 layout 展开后的跳转目标建立控制流图，在每个汇合点取各路径已赋值槽的交集。每次读取必须有定义，返回时所有写参必须有值。局部变量允许重复赋值，多写参调用先取齐读参再更新目标。所有可达路径都必须满足编译条件。LLVM 将局部槽提升为静态单赋值形式，在循环和分支间合流。

内置操作包括 `_goto`、`_branch`、`_return`、`_copy`、六种整数算术、六种比较、三种布尔运算和五种位运算。除法和取余只在执行到该路径时检查除零，最小整数除以 −1 单独按回绕语义处理。时钟、打印和其他外部效果留在调用者。整函数编译仍拒绝变长参数、无输出入口、`inplace`、容器和互递归。

- `iops` 在循环内调用 `increment_counters`。编译后两个计数器和整个循环都在 `_iops` 中，计时、打印仍留在 `test`。
- `gcd` 的第 11 行按原顺序把所有结果交给调用者，随后只有跳转和返回。v9 把这种直接尾递归编译为循环，并在产物属性 6 中记录可复用的行号。解释器检查源名称和 `‥ctime`，匹配时用已求值的实参覆盖当前帧读槽，清空局部变量和上一轮结果，从第一行继续。没有有效判定时正常压栈。
- `fib` 第 9 行递归返回后还需调用第 10 行，第 10 行递归返回后第 11 行要相加。两处都要保留父帧。v9 分别报告保留帧的原因，并将调用之间的标量计算提取为独立区域。第 7 行的区域内联了 `fibonacci_arguments`，写回 `a`、`b` 后停在第 9 行。第二次递归返回后，第 11 行区域读取 `x`、`y`，将和写入当前帧的 `[0,1]`。递归调用本身仍由 runtimec3 压栈和退栈。

### 目录锚点

layout 为读写码的 `/lib/{名称}/.implementation/{语言}/` 建立目录索引。v9 连接时绑定 `/lib/`，核对执行位置时复用函数的 `.text/` 锚点。只有发布产物才建立 `/rwkernel/llvm/` 索引。未发布时，runtimec3 直接解释执行。

runtimec3 连续执行时复用虚拟线程、库和产物目录锚点。换帧时重绑当前栈、函数和指令目录。跨帧指针的值体保存 KVSpace 绝对二进制路径，显示时转换为严格文本。线程编号是 uint64，栈号是 uint32，指令坐标保持字符串。每步仍将程序计数器写回 KVSpace。单步、宿主调用后恢复及跨进程接续都从 KVSpace 重新取得位置和目录锚点。

装载机器码时绑定每个来源的目录。每次调用都重新解析相对键 `‥ctime`，检查各来源是否仍有效。运行时不跨指令保存值地址。执行与修改程序定义应分阶段进行。

### 按目录检查和编译

命令 `bin/v9 check "$store" /lib/ --statistics -fdiagnostics-format=json` 遍历库下的源码，路径以斜线结尾时也可限定子库。每条诊断标明位置和原因。`missing-rwkernel` 表示没有登记 C 实现，`missing-rwfunc` 表示缺少函数声明，`runtime-dispatch` 表示保留宿主或槽位调度。统计按位置、原因和消息计数，末行汇总整函数、部分融合、计算读写码、保留调度、阻塞和错误。统计只输出到标准错误，生命周期为本次命令。目录内的不可融合项保留解释或原调度，硬错误使命令失败。单独指定不可融合函数仍返回失败。

`compile` 使用同样的范围并逐项发布。已发布项不会因其他项出错而撤回。`check` 和 `compile --no-publish` 都不发布。

### 从解释执行切入循环

`bin/kvlang run "$store" /lib/test --statistics` 按函数名、来源时间和目标行统计解释器的向后跳转。`resume` 也可使用相同选项。统计只覆盖本次命令，不会累计上次运行的次数。不开启选项时没有计数和编译请求。

增加 `--hot=100` 后，宿主在某条回跳第 100 次到达时同步请求一次 `v9 compile "$store" /lib/函数名 --loop=目标行`。编译耗时会计入本次运行。runtimec3 已经把跳转后的指令位置写入 KVSpace，宿主随后以同一个线程编号恢复执行。v9 只提取指定的自然循环，从当前帧读取活跃输入，禁止重放循环前的初始化。机器码仍需通过来源时间和参数检查。不可融合时 v9 输出原因并返回 3，宿主继续解释，其他编译错误终止本次命令。此行为不改变普通的整函数编译。

### 自动提取循环

v9 优先编译整个函数。源码语法树中的 `while`、`for` 和带标签的块标记可能含有循环的函数。整函数编译受阻时，对这些函数尝试提取循环。无循环的函数也可以在宿主调用等边界之间提取连续的标量计算。需保留调用帧的递归函数可以提取调用间的计算。

区域入口、出口和尾调用行号必须与解释器一致。v9 逐行核对可达指令的调用种类、名称、读写数量、槽位、类型及标量常量，包括跳转目标。位置不一致时报告 `layout-mismatch` 并停止发布。

LLVM 的 `LoopInfo` 和支配树识别自然循环，后支配树找出各退出路径的公共汇合点。v9 检查从入口至汇合点之间的读写及副作用，并将前置块中只有一条路径的标量初始化纳入编译区。提取范围只有一个入口和一个出口，允许 `break` 到同一出口。区域内允许标量局部变量、只读标量入参、固定形状连续数组读取、受限的原地写入、基础运算、可内联的标量函数、计算读写码和跳转。含宿主调用或不可内联调用的外层循环仍可在内部找到独立的可编译循环。

对已布局的 `matmul` 执行 `bin/v9 compile "$store" /lib/test` 可以提取三层计算循环。v9 按 `compactarray/_at` 的声明检查维数、元素类型和索引，并记录实现的来源时间。runtimec3 在入口核对实际类型和字节数，直接传入当前 KVSpace 值体的进程内地址。每一维都进行无符号边界检查，负数或越界返回 `-ERANGE`。LLVM 分别执行浮点乘法和加法，保持累加顺序。数组初始化、计时和打印仍由原程序执行。

对已布局的 `quicksort` 执行 `bin/v9 compile "$store" /lib/test`，v9 提取读取枢轴、初始化下标和循环分区的指令。读参为 `hi`、`lo`，写参为 `inplace arr`、`ii`、`pivot`。最后一次枢轴交换和显式栈操作仍在区域外。编译条件如下。

- 只允许一个局部 `[N]int64` 数组。入口前的所有路径都经过该数组的 `compactarray/_fill`，区域内的 `_at` 和 `_set` 共用同一个值体。BufferArray 的每次 XValue 分配容量固定。以 `string/_concat` 写回原键为例，内容增长仍在容量内时可复用原分配，超出容量时 `kvspaceRealloc` 分配新的 XValue，键保持不变。v9 跨过可能扩容的操作后必须重新取得值体地址。整数映射的子键可以缺失。两者均不适用本条原地写入规则。
- 最内层循环的游标从下界开始，在小于上界时继续，每次回边前恰好加一。分区下标从下界减一开始，每轮最多加一，使用它的每条路径都必须先执行这次加一。因此交换时有 `lo ≤ ii ≤ jj < hi`，允许两个下标相同。拒绝除法、取余和无法证明范围的下标。
- 机器码在首次访问前检查 `0 ≤ lo ≤ hi < N`。不满足时返回 `-ENOEXEC`，runtimec3 从区域入口解释，保留越界前的合法写入和实际出错位置。通过检查后直接按程序顺序读写值体，退出时只写回后续需要的标量。调用期间不得并发修改该数组。允许在区域外暂停和恢复，进程在机器码中途终止时没有回滚保证。

以 `prime_sieve` 为例，执行 `v9 compile "$store" /lib/prime_sieve` 后，原函数及其调用名保持不变。v9 按当前布局自动产生 `/rwkernel/llvm/_prime_sieve.region.6`。末尾数字是入口行号。第 6、7 行的初始化和第 11 行开始的试除循环一起编译，入口只读入 `candidate`，退出后只写回 `accepted`。LLVM 可以推导出除数从 2 开始递增。第一次判断就退出时保留初值 1，遇到整除时写回 0。解释器从第 15 行继续执行。行号来自控制流图，重新布局后可能变化。

循环和递归调用之间的计算共用 `_函数名.region.入口行号`。执行 `v9 emit "$store" /lib/fib llvm --region=7` 可单独查看第 7 行区域的 LLVM 中间表示。

`runvthread` 在启动、恢复、跳转或切换调用帧时查找当前行的区域，核验原函数及内联依赖的 `‥ctime`，沿用当前栈帧。缺少有效产物就按原指令解释。`stepvthread` 始终单步解释。`v9 check` 和 `v9 compile --no-publish` 只验证编译，不写入产物。一个函数可以有多个独立的区域产物。

### 机器码与调用约定

编译 `/lib/math/score` 得到 `/rwkernel/llvm/math/_score`。完整调用名是 `math/_score`。每个键保存一个本机产物，多指令集并存的命名仍待确定。

v9 用 LLVM C++ 接口构造中间表示，运行优化流水线，在内存中生成本机目标文件并按函数符号提取代码节。Clang 仅用于把 KVSpace 中的 C 读写码源码转换为可链接的中间表示。入口必须位于节首，代码节中不能有重定位项。这样能在发布前拒绝依赖其他节或外部符号的代码。编译器关闭了循环向量化和相邻标量向量化，避免 x86-64 等目标把常量移到独立的数据节。

```text
KVSpace XValue
  head    16 bytes   bodylen:u64 | attrslen:u16 | padding:6
  body    N bytes    native instructions
  attrs              langtype | architecture | slot signature | source ctimes | optional tail rows | optional region bindings | optional C binding
```

`bodylen` 即代码长度。第一个字节是入口，机器码不含地址或自定义文件头。按属性编号升序列出编码。

| 属性编号 | 内容 |
| --- | --- |
| 1 | `[N]uint8`，N 为机器码字节数 |
| 3 | 目标架构 `aarch64` 或 `x86_64`，无结尾零字节 |
| 4 | 两个小端 uint16，依次为每组输入和输出的槽数，随后一个字节表示是否可能返回错误，再按先输入后输出排列每个槽的类型掩码，每槽一个字节 |
| 5 | 每个来源的 64 位小端 `ctime` 和以零字节结束的 UTF-8 相对路径，如 `score` 或 `_abs/.implementation/c`，相对根为 `/lib/`。入口排在最前，重复展开只记录一次 |
| 6 | 可选。按升序存放可复用当前帧的直接尾调用行号，每个行号是小端 uint32 |
| 7 | 区域产物专用。小端 uint32 出口行号，随后按属性 4 的顺序存放每个槽位。每项依次为小端 uint16 路径字节数、小端 uint16 类型字节数、相对栈帧的 KVSpace 二进制路径、无结尾零字节的类型串 |
| 8 | 可选。数学函数名按槽序排列，每个名字以零字节结尾。装载时只绑定清单允许的函数 |

v9 在单次编译中复用读过的声明，发布前直接从 KVSpace 重读每个来源的变更时间。提取区域时按槽位名合并重复读写，提前编码每个输入和输出。runtimec3 在区域入口用当前栈帧锚点解析二进制路径并核对具体类型和数组形状。区域内部直接使用传入的值或数组地址。标量输出在成功后按相对路径写回。

每条属性使用 KVSpace 的一字节标签和两字节长度。属性区总长度超过 65535 字节时，v9 在发布前拒绝编译产物。两类机器码共用以下入口签名。第三个参数传递类型标签，第四个参数传递装载时绑定的函数表

```c
typedef void (*MathFunction)(void);
int _score(const uint64_t *reads, uint64_t *writes, uint8_t *types, const MathFunction *math);
```

返回 0 表示成功，失败返回负错误码。标量槽保存 64 位位模式。只读数组的读槽标记为 16，原地数组只占一个标记为 32 的写槽。两者都要求带类型的单次调用，由调用方提前填入与编译形状一致的值体地址。该地址仅在本次同步调用中使用，机器码和 KVSpace 槽位绑定均不持久化它。第 i 个读参对应 `reads[i-1]`，第 i 个写参对应 `writes[i-1]`。顺序由形参列号决定，与赋值先后无关。调用方可以用 `_` 丢弃某个结果。解释器在 `_return` 时确认全部写参已赋值，成功后才写回调用方。标量结果在失败时保留原值。入口地址只存在于当前进程。

## 入口与有效期

1. 调用方用 KVSpace 连接初始化 `KVLangRuntime`，其余字段置零。仅装载可信的本机产物。调用方须确保读取定义、核对时间及装载期间，其他写入者不会同时改写所读数据。
2. `interpretrwfunc` 逐行解释普通调用。`launchrwkernel` 首次调用编译入口时自动从 KVSpace 装载，也可提前用 `loadrwkernel` 指定产物键。重复装载有效入口返回 `-EEXIST`。
3. 装载时校验类型、架构、参数数量及来源。机器码复制一次，写入进程私有的匿名页，刷新指令缓存后切为只读可执行。入口按 16 字节对齐，多个入口共用一页。KVSpace 数据页权限不变。
4. 每次调用核对入口、展开函数和融合实现的 `‥ctime`。来源变化时移除旧入口，按同名键装载新产物。产物过期返回 `-ESTALE`，缺少产物返回 `-ENOENT`，参数数量不符返回 `-EINVAL`。这些错误都发生在写回之前。页上最后一个入口移除时回收整页。
5. `launchrwkernelbatch` 把多行独立参数作为一次调用。每行按形参顺序连续存放，行数须为正，多行时读写区域不能重叠。批首只绑定一次，随后逐行通过同一函数指针执行。单行和不会失败的入口直接写调用方数组。可能失败的多行机器码调用先暂存结果，整批成功后才写回。批内不再读取机器码、复制指令或切换内存权限。入口绑定后发生的定义变更在下一次调用时检查。单行调用等价于行数为 1。
6. 同一实例的装载、执行机器码和卸载互斥，冲突返回 `-EBUSY`。调用方须等整批返回后再读取输出。停止使用时先 `unloadrwkernels`，再 `kvspaceClose`。卸载后再次调用会重新装载。

## 查看融合诊断

```sh
bin/v9 check "$store" /lib/test -Rpass=fusion -Rpass-missed=fusion
bin/v9 check "$store" /lib/test -fdiagnostics-format=json
bin/v9 compile "$store" /lib/test -Werror=partial-fusion
```

诊断写入标准错误。JSON 模式每行一个对象，字段为 `level`、`code`、`location`、`message`。标准输出保留检查计划、发布键或生成的代码。源码解析失败时标出 `.src`，指令位置使用 KVSpace 的 `.text/[行,列]`，负列是读参，正列是写参。C 源码可定位到 `.src` 的行和列。调用链用 `note` 标出上层调用点。

| 选项（按名称升序） | 用途 |
| --- | --- |
| `-Rpass-missed=fusion` | 报告未融合的循环头、阻断行及原因。`check` 默认显示 |
| `-Rpass=fusion` | 报告每个参与融合的函数、产物和原指令行数，排除区域末尾合成的返回指令。JSON 模式的 `check` 默认显示 |
| `-Wdivision-by-zero` | 入口函数的整除或取余指令使用常量零作除数 |
| `-Wpartial-fusion` | 仅部分循环可融合，给出整函数被拒绝的原因 |
| `-Wunanchored-key` | 在参与融合的 C 实现及其可达函数中，LLVM 确认 `kvspaceResolveOffset` 的第三个实参为空。重复查询同一目录时可使用目录锚点和相对后缀 |

三类警告默认开启。`-Wno-名称` 关闭指定警告，`-Werror=名称` 或 `-Werror` 将指定警告或全部警告升级为错误。错误返回非零并阻止本次发布。普通警告允许发布可融合的区域。检查失败不删除之前的产物。

运行时寻址有外部依赖，使用锚点也不能令它成为纯计算。审查 runtimec3 或 v9 自身的 C/C++ 源码时，在构建调用方时加 `-DKVSPACE_WARN_UNANCHORED_KEY=1`，使用支持该开关的 KVSpace 头文件。开启了 `-Werror` 的项目可以在单独审查时为 Clang 加 `-Wno-error=user-defined-warnings`，为 GCC 加 `-Wno-error=attribute-warning`。

## 编译完整计算函数

在仓库根目录运行以下命令。函数体由 layout 登记到同一个 KVSpace，v9 无需读取工程源码。

```sh
store="shm://$(mktemp -d)/library"
bin/kvlanglayout rwkernel "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout tutorial/runtimec/06-algo/gcd.kv "$store"
sed 's/__SCALE__/2000/g' benchmark/cases/iops/iops.kv | bin/kvlanglayout /dev/stdin "$store"
bin/v9 check "$store" /lib/gcd
bin/v9 compile "$store" /lib/gcd
bin/v9 compile "$store" /lib/iops --no-publish
bin/kvlang run "$store" /lib/test
bin/v9 compile "$store" /lib/iops
bin/kvlang run "$store" /lib/test
```

`v9 compile` 默认把机器码发布到 `/rwkernel/llvm/_iops`。`--no-publish` 完成编译验证，保留已有产物。普通调用优先使用与目标架构、来源时间一致的机器码，缺失或过期时解释当前定义。显式 `_iops` 调用仍要求读写码可用。

`kvlang run <连接地址> /lib/test` 接收无读写参数的入口，把虚拟线程编号写到标准错误。`kvlang resume <连接地址> <vid>` 从现有的 `/vthread/@uint64:<vid>/‥pc` 和栈帧继续。运行中的线程和等待宿主处理的线程都可以接续。已完成或出错的线程不能重新执行。

runtimec3 统一向目标架构发射读写码。包含 `kvlang_runtime.h` 的 C 实现登记为 `host`。构建 `kvlang` 时根据源码路径和首行签名生成宿主入口表。解释器在宿主调用处保留 `‥pc`，将 `‥status` 写成 `host`。宿主按签名校验和绑定读写槽，完成后才推进指令。终端、文件、进程、HTTP、JSON 和 layout 操作由宿主实现。更新宿主源码后要重新构建并登记。v9 只融合可证明无外部依赖的计算。

`json/_from` 将异构对象和数组写成 `map`。对象头的值体为空，数组头的值体为单字节 `[`。每个子键保存真实类型和值，数组元素使用从零开始的 int64 路径段。空名称和包含 `/` 的对象成员无法直接表示为一个键段。`json/_to` 根据值类型和子键重建文本。`networld/proc/_exec` 接受两个 `'[int64]'[]char/utf32` 参数，依次为命令参数和环境变量。只绑定退出码时继承标准输出和标准错误，绑定相应写槽时直接写入 KVSpace 的 `[]uint8` 或 `[]char/utf32`。

## 本地 C 验收

在仓库根目录执行。先把 `KVSPACE_SRC` 设为 KVSpace 源码目录。实验输入和 C 驱动保存在本地忽略的 `workspace/676/`。

```sh
make layout runtimec3 v9 KVSPACE_SRC="$KVSPACE_SRC"
cc -std=c11 -O3 -Iruntimec3/include -I"$KVSPACE_SRC/include" \
  workspace/676/launchrwkernel.c -Llib -lruntimec3 -lkvspace \
  -Wl,-rpath,"$PWD/lib" -o build/runtimec3/launchrwkernel
store="shm://$(mktemp -d)/library"
bin/kvlanglayout workspace/676/score.kv "$store"
build/runtimec3/launchrwkernel "$store"
bin/v9 emit "$store" /lib/score llvm
bin/v9 compile "$store" /lib/affine
bin/v9 compile "$store" /lib/score
bin/v9 compile "$store" /lib/sum_difference
bin/v9 compile "$store" /lib/combine
build/runtimec3/launchrwkernel "$store" --compiled
```

输入 `(3,4,5)` 时，纯解释 `score` 执行 `_mul → _add → _mul`，部分融合 `partial` 执行 `_affine → _mul`，完整融合 `full` 执行 `_score`。三者及直接调用 `launchrwkernel` 都得到 289。驱动另外检查了 `report` 缺少打印入口时不写回、重复装载、参数不符、批量结果和卸载后页的回收。

`combine(3,4)` 调用 `sum_difference`，先写和，再写积，按声明顺序返回 `(-7,7)`。`mixed` 仅编译内层，结果相同。`fused` 交换 `_combine` 的两个输出，得到 `(7,-7)`。`interrupted` 写入第一个结果后因找不到 `_missing` 而失败，调用方的两个输出都保持原值。Python 脚本可在宿主侧记录打印并对照结果。只编译 `affine` 时，`report(3,4,5)` 在脚本中的返回值和打印记录都是 17。
