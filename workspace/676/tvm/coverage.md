# KVLang 经过 TVM 编译到 CUDA 的覆盖与反例

对应 [#676](https://github.com/array2d/kvlang/issues/676)、[#703](https://github.com/array2d/kvlang/issues/703)、[#708](https://github.com/array2d/kvlang/issues/708)。源程序在 [kernels.kv](kernels.kv)，验证器在 [sweep.py](sweep.py)，最小示例见 [README](README.md)。

**最先要规定的是一次写入覆盖哪一片数据，以及哪些写入允许换序。** 实验里，`w` 可以只改 131 个元素中的 3 个。即使全行每个元素都读过，行和也会随并行归约顺序从 1 变成 2。单凭路径级读写码，编译器无法决定能否丢弃旧缓冲区或改变浮点累加顺序。

## 结果和边界

在 117 的 NVIDIA GeForce RTX 2060（计算能力 7.5，`sm_75`）上，TVM 0.25.0.post1 与 CUDA Toolkit 12.6 把 154 个 KVLang 函数编成 154 个 CUDA 入口。每轮均在设备上启动全部入口。其中 153 个对照实际 `kvlang call`，`spin` 单独校验设备时钟。三轮共 62,396 个可与主机比较的输出元素，61,675 个编码完全相同，其余 721 个通过浮点容差检查。

按复现章节从独立目录重新生成对照程序，三组输入各自得到的 `kernels.tir`、`kernels.cu` 和 `kernels.cubin` 与首轮对应文件逐字节相同。时钟周期和原生并发归约的结果可能变化，表中保留首次完整运行的观测值。

按 `activate` 的动态数组长度递增排列。该长度在生成设备代码时特化，其他算子的形状由各自声明确定。预绑定指调用前就有输出键，新建指调用时尚无输出键。

| 动态长度 | 随机种子 | 输出初态 | 整个函数逐字节相同 | 相同元素 / 总元素 | 容差内有位差 | 最大绝对误差 | 时钟周期 |
| ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 676 | 预绑定 | 138/153 | 20,449 / 20,670 | 221 | 4.55 × 10⁻¹³ | 4,111 |
| 131 | 708 | 预绑定 | 136/153 | 20,561 / 20,800 | 239 | 1.43 × 10⁻¹⁴ | 4,111 |
| 257 | 709 | 新建 | 135/153 | 20,665 / 20,926 | 261 | 1.43 × 10⁻¹⁴ | 4,111 |

- 主机比较先按字节检查。只有含指定数学函数的计算计划才允许 `float64` 结果按 `math.isclose` 比较，相对容差 10⁻¹²，绝对容差 10⁻¹³。整数、布尔和各精度的纯搬运要求逐字节一致。本实验的 TVM 路径关闭乘加融合。每个设备实参分别分配，检查两端各 1,024 字节的哨兵和只读输入。
- 此前另有 93 项原生 CUDA 对照，覆盖下文 88 组入口，另有 3 个额外的类型实例及 `kvtorch` 的 2 个视频取样布局。这里计入了有限输入、局部结果、串行和随机数重放。并行反例单独记录。
- 每轮还在同一设备上装入另外 300 个生成的 CUDA 入口。DeepX-Infer 有 231 个，DeepX 有 64 个，DeepX-RWKernelCompiler 有 5 个。另执行 17 个 Triton 入口。每项都与 KVLang 编译出的结果进行对照，下文列出取样、数据转换、容差及限制。一个 KVLang 函数可用于多个原生入口，三类计数不能相加当作新算子数量。
- 117 无法执行 `sm_80` 专用指令。完整的 `prefill.cu` 以 `sm_75` 编译时，`cp.async` 要求 `sm_80` 或更高。实验提取可独立执行的设备函数，用 `sm_80` 交叉编译另外三组，并用 `cuobjdump` 检查符号。未做跨卡通信、性能测量、完整模型推理或 KVLang 正式 `.isa` 分发。

## 从读写指令到设备代码

1. `rwkernellayout` 装入实际内核声明，`kvlangLayoutCode` 将整份源程序布局进独立 KVSpace，`kvlangLayoutVisitFunction` 读取类型、参数位置、常量、跳转与操作。主机执行与设备执行使用同一批输入。
2. 从跳转关系找分支汇合点，恢复条件分支和计数循环。检查外层循环变量是否出现在每次输出写入和输出回读的同一维度。可拆分的连续外层维度展平到线程，块大小至多 128。间接写、顺序依赖、无法拆开的内层归约保留顺序。
3. 生成 TVM 张量中间表示（TIR），交给 TVM 生成 CUDA，再用 `nvcc` 生成二进制 `cubin`，通过 CUDA 驱动装载并启动。设备代码来自函数体。原生对照、输入构造、时钟内建和两种实验归约调度在验证器里显式定义。
4. 默认样本里 `dotfour`、`fillfour`、`scatteradd`、`emitrecords`、`remember`、`schedule`、`accept`、`repeatsequence`、`choose`、`addresspairs`、`prepareanchors`、`dispatchgroups`、`encodeindices` 和 `spin` 采用单线程。长度为 1 的 `activate` 也是单元素。此循环分析只适用于这批受限函数，尚未证明任意控制流、间接别名或循环携带的标量依赖都可安全并行。

## 从实验得到的语言约束

### 1. 路径读写、元素覆盖和旧值保留分开表达

`dropout` 的写参允许 `rw`，布局从函数体推导出 `w`。未命中时，程序没有读取旧元素的指令。由此推不出其余位置可以被覆盖。用 131 项 `float64` 数组实测，按命中数递增排列。

| 命中元素数 | 调用前没有输出键 | 调用前有输出键 |
| ---: | --- | --- |
| 0 | 调用后仍无键 | 1,048 字节保持原样 |
| 3 | 第一次写时创建数组并清零，最终 131 项全零 | 命中 3 项清零，剩余 128 项保留 |

保留 [#703](https://github.com/array2d/kvlang/issues/703) 的 `r/R`、`w/W`。路径级的「一定写」只能说明在约定执行路径上发生写入。另需证明所有可观察元素都被覆盖，才能消去旧存储。未创建键与已分配的全零数组也要区分。这里对无写入时键的存在性做了主机检查，设备数组本身不表达键是否存在。

原生 `draft.capture` 只写每行 5 层中的 1 层。对照时预填非零数据，检查整块输出。换用新建输出时未写层保持零值。另一个例子是 `draft.history` 从第 4096 列开始写。即使只运行 64 列，也必须保留偏移量对应的权重区间。推荐把目标访问区间和写覆盖条件作为布局推导结果，对无法推导的设备实现要求显式声明。

把同一个键同时传给读参和独立写参，实测调用报 `Invalid argument`。合法原地变更通过单个读写参表达。下一步需要把别名关系扩展到切片、间接索引、设备地址和分片。函数体访问的全局路径也应在签名中明示，编译前拒绝未声明访问。

### 2. 归约顺序是结果契约的一部分

`--ordering` 从 `sumrows` 的真实读写指令识别行和，再生成两种带共享内存与同步的调度。17 行各 13 项，每行以 `[1e16, 1.0, -1e16, 1.0]` 开头，后面补零。主机顺序求和、每行一线程、共享内存装载后顺序累加均得到 **1**。共享内存二叉树归约得到 **2**。结果在 17 行全部复现。若没有允许重排的声明，默认保持原有顺序。需要并行归约时，明确运算、幺元、累加精度、顺序和允许的误差。

另对 `deepx-compute-cuda` 的 `reduce_miaobyte.cu` 直接测试。四个原生入口以单线程启动均与顺序结果相同。种子 708 改为 2 块、每块 128 线程，按入口名升序记录 3 次与主机结果有位差的行数，分母为 17。并发结果可能随执行顺序变化。

| 原生入口 | 第一次 | 第二次 | 第三次 | 最大绝对差 |
| --- | ---: | ---: | ---: | ---: |
| `max_kernel` | 17 | 17 | 17 | 5.5 |
| `min_kernel` | 14 | 13 | 13 | 5.375 |
| `prod_kernel` | 2 | 2 | 2 | 0 |
| `sum_kernel` | 0 | 0 | 0 | 0 |

`cuda_math.cuh` 的最大值、最小值更新对同一地址做普通读写。多个线程可能覆盖彼此的结果。乘积观察到零值的符号位差异。编译器应要求写区域互斥、由指定线程唯一写回、或具有定义完整的原子与归约规则。原子更新仅保证一次更新不可分割，无法单独保证浮点顺序。

### 3. 元素类型、计算精度和物理编码分层

这轮扩展了 `ndarray/_at`、`_set`、`_fill`、`_numel`、`_shape`。下标取出类型由数组元素决定，写入值必须同型，索引为 `int64`。静态秩和常量越界在布局时检查。下列 13 种内建类型均做了单元素和多维主机测试，以及主机到设备的逐字节搬运对照。

- `bool`
- `int8`、`int16`、`int32`、`int64`
- `uint8`、`uint16`、`uint32`、`uint64`
- `float16`、`bfloat16`、`float32`、`float64`

单独编译并运行 13 个 `def first_类型(*[1]类型 #pattern) -> (*类型 #result)`，函数体只做 `*result = ndarray/_at(*pattern, 0)`。原始元素、解释器标量、117 上的设备标量三者逐位一致。这组最小用例独立于 154 项批量测试。主机另测 `[]` 单元素、`[+]` 实参形状为 2 × 3，以及长度为 1 时动态下标 −1、1、9223372036854775807。越界读写均报错且不创建目标键。此处的动态越界拒绝只验证了主机，设备实验依赖已知合法的输入域，尚无通用的设备错误传播机制。

还修正了 v9 融合路径按 8 字节寻址布尔数组的问题。下标 130 现在偏移 130 字节。当前 v9 可融合的标量包括 `bool`、`int64`、`float32`、`float64`。解释器和本实验的 TVM 路径可运行上述 13 种搬运。

`singleprecision` 对 131 对 `float32` 输入分别执行四则、取负和六种比较。解释执行、v9 融合与 TVM 在 RTX 2060 上执行的 1,441 个结果逐位一致。操作数必须同型，每一步按单精度舍入。CUDA 编译须保留次正规数、使用精确除法和平方根，并关闭乘加收缩。

`float16`、`bfloat16` 缺少对应算术规则。声明 `def float8/e4m3 [8]bit` 能表达位宽，当前内建取元素操作仍拒绝这种用户定义类型。`projectpacked` 用显式字节拆分 4 位数和共享指数。需要分别定义存储位宽、数值解释、累加类型、转换、舍入、溢出和打包布局，才能检查混合精度程序。

常量编码也会改变算法。在本机 TVM 版本上，将 `1e-20` 作为普通双精度字面量交给 CUDA 代码生成器，输出的十进制文本变成了零，零向量归一化随之产生非数。两个编译入口都改为传递 64 位整数位型，在设备端用 `__longlong_as_double` 还原。`exactconstants` 的 33 × 4 项逐字节一致。缓存编码另有 8 处正负零反例，零转角时省去乘零和加减会改变符号位。位级等价与容差内数值相等必须分别声明。

### 4. 把设备能力和协作方式放在 rwkernel 层

- `.kv` 中普通 `def` 加 `on gpu/nvidia` 会被拒绝。以下划线定义 rwkernel 也会被拒绝。现有外部 rwkernel 声明已有设备目标，缺口在于从同一 rwfunc 约束生成并检查多个设备实现。
- `parallel (index in 4)` 无法解析。`scratch:[4]float64 = []` 可以布局。本实验把这类局部数组映射到 TVM 的线程私有存储，显式按形状清零。现有语法缺少线程块内共享、参与线程和同步范围。`cuda/_threadindex`、`cuda/_barrier`、`cuda/_atomicadd` 和 `cuda/_clock64` 可作为外部调用进入布局，实际运行缺少登记的实现。`spin` 由实验后端将最后一个调用降为 CUDA `clock64()`，要求至少经过 4,096 个周期。只对照原生条件写出的值，循环次数由设备调度决定。
- 原生 `init_miaobyte.cu` 以 `threadIdx.x` 作为随机序列编号。两块各 128 线程时，均匀、正态和丢弃掩码三例的前 3 个抽样值与第 128 至 130 项重复。KVLang 用显式给定的样本重放计算。建议用种子、全局逻辑位置和抽样序号定义随机流，避免分块改变随机语义。

### 5. 先补能验证的约束

按编译依赖顺序排列。表里的行为是建议规则，当前实验只检查了其中一部分。

| 顺序 | 位置 | 编译前必须回答的问题 | 直接证据 |
| ---: | --- | --- | --- |
| 1 | rwfunc | 所有全局访问是否列入参数，输入和输出会否别名，哪些元素一定写入，未写元素与缺失键如何处理 | `dropout`、`capturelayer`、`remember` |
| 2 | rwfunc | 是否允许改变求值顺序，采用何种元素类型、累加精度、舍入和随机编号 | `sumrows`、`exactconstants`、`uniform` |
| 3 | rwkernel | 哪些线程可并行，读写所在的存储层级、区域、屏障和归约规则是什么 | `scatteradd`、`dispatchgroups`、`partialattention` |
| 4 | .isa | 目标设备是否实现所需指令，参数的位宽、顺序、对齐及启动几何是否满足约束 | 布尔数组下标偏移、`cp.async`、`spin` |

建议 `rwfunc` 给出路径效果、形状、写区域、别名和数值规则。`rwkernel` 选择目标、分块、线程绑定、地址空间、原子操作、同步和指令能力。生成 `.isa` 时固化设备符号、参数布局、启动尺寸与最低计算能力。每个实现都必须满足同一份可观察结果契约。对于无法证明安全的并行变换，编译器应拒绝该调度。

## 静态 CUDA 入口逐项对照

在 `array2d` 本地一级仓库中枚举 Git 跟踪的 `.cu`、`.cuh` 文件。数有函数体的 `__global__ void` 定义，排除前置声明。以「仓库、文件、入口名」分组，同名重载合并，保留定义数。`deepx/oldhreo/executor/op-cuda` 的 18 个文件与 `deepx-compute-cuda` 逐字节相同，只计一次。基准提交用于定位工作树，实验使用当时的本地代码，包括 KVLang 尚未提交的运行时测试入口。

按仓库名升序排列。每组可以有多个模板实例，运行一个实例不能证明所有重载和所有形状正确。

| 仓库 | 基准提交 | 定义数 | 分组数 | 在 117 有原生执行对照 | 仅交叉编译 |
| --- | --- | ---: | ---: | ---: | ---: |
| deepx-compute-cuda | `b4edba8` | 68 | 53 | 53 | 0 |
| deepx-infer | `9e7d008` | 24 | 24 | 21 | 3 |
| kvlang | `1e62f5f6` | 7 | 7 | 7 | 0 |
| podperf | `a7bd2d7` | 7 | 7 | 7 | 0 |
| **合计** | | **106** | **91** | **88** | **3** |

下表按仓库、文件名和入口名升序排列。链接指向对应的 KVLang 函数。对照口径按组数递减列出。

- **原生 61 组**。在选定类型与形状下对照原生输出，部分样本有精度和输入域限制。
- **局部 19 组**。对照指定子集、分支、字段或等价数值，表内说明限制。
- **串行 4 组**。原生顺序输出作为对照，原生并行结果单独观测。
- **重放 3 组**。原生生成随机样本，KVLang 设备代码接收相同样本，再核对变换结果。
- **仅交叉编译 3 组**。原生只检查生成的 `sm_80` 符号，KVLang 缩小模型单独在 `sm_75` 运行并比对主机。
- **设备专测 1 组**。原生时钟循环与 TVM 设备代码核对条件写入，主机解释器缺少对应设备原语。

### `deepx-compute-cuda`

| 文件 | CUDA 入口 | 定义数 | KVLang 函数 | 原生对照 | 核对范围 |
| --- | --- | ---: | --- | --- | --- |
| `changeshape_miaobyte.cu` | `broadcastTo_kernel` | 1 | [`broadcast`](kernels.kv#L688) | 原生 | 向量扩展为 11×13。 |
| `changeshape_miaobyte.cu` | `concat_kernel` | 1 | [`concatenate`](kernels.kv#L672) | 原生 | 两块宽 7 和 6，沿第 2 轴拼接。 |
| `changeshape_miaobyte.cu` | `indexselect_kernel` | 1 | [`gather`](kernels.kv#L700) | 原生 | 按第 1 轴选 11 行，含重复下标。 |
| `changeshape_miaobyte.cu` | `repeat_kernel` | 1 | [`repeat`](kernels.kv#L712) | 原生 | 按两轴重复 2 和 3 次。 |
| `changeshape_miaobyte.cu` | `transpose_kernel` | 1 | [`transpose`](kernels.kv#L660) | 原生 | 11×13 转 13×11。 |
| `elementwise_miaobyte_basic.cu` | `add_kernel` | 1 | [`add`](kernels.kv#L206) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `addscalar_kernel` | 1 | [`addscalar`](kernels.kv#L214) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `div_kernel` | 1 | [`divide`](kernels.kv#L262) | 原生 | double 实例，除法使用非零分母。 |
| `elementwise_miaobyte_basic.cu` | `divscalar_kernel` | 1 | [`dividescalar`](kernels.kv#L270) | 原生 | double 实例，除法使用非零分母。 |
| `elementwise_miaobyte_basic.cu` | `invert_kernel` | 2 | [`invert`](kernels.kv#L286)、[`invertboolean`](kernels.kv#L294) | 原生 | int64 按位取反，bool 逻辑取反。 |
| `elementwise_miaobyte_basic.cu` | `mul_kernel` | 1 | [`multiply`](kernels.kv#L246) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `mulscalar_kernel` | 1 | [`multiplyscalar`](kernels.kv#L254) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `rdivscalar_kernel` | 1 | [`reversedivide`](kernels.kv#L278) | 原生 | double 实例，除法使用非零分母。 |
| `elementwise_miaobyte_basic.cu` | `rsubscalar_kernel` | 1 | [`reversesubtract`](kernels.kv#L238) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `sub_kernel` | 1 | [`subtract`](kernels.kv#L222) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `subscalar_kernel` | 1 | [`subtractscalar`](kernels.kv#L230) | 原生 | double 实例，逐项比较。 |
| `elementwise_miaobyte_basic.cu` | `todtype_kernel` | 1 | [`castinteger`](kernels.kv#L190)、[`widen`](kernels.kv#L198) | 原生 | float64 转 int64、float32 转 float64。 |
| `elementwise_miaobyte_compare.cu` | `equal_kernel` | 2 | [`equal`](kernels.kv#L350) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `equalscalar_kernel` | 1 | [`equalscalar`](kernels.kv#L362) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `equalscalarwithepsilon_kernel` | 1 | [`nearequalscalar`](kernels.kv#L462) | 原生 | 差值绝对值与 0.125 比较，含相等边界。 |
| `elementwise_miaobyte_compare.cu` | `equalwithepsilon_kernel` | 2 | [`nearequal`](kernels.kv#L446) | 原生 | 差值绝对值与 0.125 比较，含相等边界。 |
| `elementwise_miaobyte_compare.cu` | `greater_kernel` | 1 | [`greater`](kernels.kv#L422) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `greaterscalar_kernel` | 1 | [`greaterscalar`](kernels.kv#L434) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `less_kernel` | 1 | [`less`](kernels.kv#L398) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `lessscalar_kernel` | 1 | [`lessscalar`](kernels.kv#L410) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `max_kernel` | 2 | [`maximum`](kernels.kv#L302) | 原生 | double 重载，未验证 8 位浮点重载。 |
| `elementwise_miaobyte_compare.cu` | `maxscalar_kernel` | 2 | [`maximumscalar`](kernels.kv#L314) | 原生 | double 重载，未验证 8 位浮点重载。 |
| `elementwise_miaobyte_compare.cu` | `min_kernel` | 2 | [`minimum`](kernels.kv#L326) | 原生 | double 重载，未验证 8 位浮点重载。 |
| `elementwise_miaobyte_compare.cu` | `minscalar_kernel` | 2 | [`minimumscalar`](kernels.kv#L338) | 原生 | double 重载，未验证 8 位浮点重载。 |
| `elementwise_miaobyte_compare.cu` | `notequal_kernel` | 1 | [`unequal`](kernels.kv#L374) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `notequalscalar_kernel` | 1 | [`unequalscalar`](kernels.kv#L386) | 原生 | 原生 bool 与 KVLang 取值为 0 或 1 的 uint8 逐字节比较。 |
| `elementwise_miaobyte_compare.cu` | `notequalscalarwithepsilon_kernel` | 1 | [`farapartscalar`](kernels.kv#L494) | 原生 | 差值绝对值与 0.125 比较，含相等边界。 |
| `elementwise_miaobyte_compare.cu` | `notequalwithepsilon_kernel` | 1 | [`farapart`](kernels.kv#L478) | 原生 | 差值绝对值与 0.125 比较，含相等边界。 |
| `elementwise_miaobyte_compare.cu` | `switch_kernel` | 2 | [`selectcase`](kernels.kv#L510)、[`selectboolean`](kernels.kv#L518) | 原生 | 整数三选一、布尔二选一。原生传设备指针表。 |
| `elementwise_miaobyte_sin.cu` | `cos_kernel` | 4 | [`cosine`](kernels.kv#L538) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sin.cu` | `sin_kernel` | 4 | [`sine`](kernels.kv#L530) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sin.cu` | `tan_kernel` | 2 | [`tangent`](kernels.kv#L546) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `exp_kernel` | 1 | [`exponential`](kernels.kv#L570) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `log_kernel` | 1 | [`logarithm`](kernels.kv#L562) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `pow_kernel` | 1 | [`power`](kernels.kv#L578) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `powscalar_kernel` | 1 | [`powerscalar`](kernels.kv#L586) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `rpowscalar_kernel` | 1 | [`reversepower`](kernels.kv#L594) | 原生 | double 实例，比较同一输入的原生结果。 |
| `elementwise_miaobyte_sqrt.cu` | `sqrt_kernel` | 1 | [`squareroot`](kernels.kv#L554) | 原生 | double 实例，比较同一输入的原生结果。 |
| `init_miaobyte.cu` | `dropout_kernel` | 1 | [`dropout`](kernels.kv#L634) | 重放 | 重放均匀样本，阈值 0.375，验证条件写。 |
| `init_miaobyte.cu` | `kernel_arange` | 1 | [`progression`](kernels.kv#L610) | 原生 | 步长和起点为二进制可精确表示的小数。 |
| `init_miaobyte.cu` | `kernel_constant` | 1 | [`constant`](kernels.kv#L602) | 原生 | 1.25 填充 132 项。 |
| `init_miaobyte.cu` | `kernel_normal` | 1 | [`normal`](kernels.kv#L626) | 重放 | 重放标准正态样本，均值 0、标准差 2。 |
| `init_miaobyte.cu` | `kernel_uniform` | 1 | [`uniform`](kernels.kv#L618) | 重放 | 重放单位区间样本，映射到 0 至 2。 |
| `reduce_miaobyte.cu` | `max_kernel` | 1 | [`maximumrows`](kernels.kv#L752) | 串行 | 并行版多线程更新同一位置，实测错误。 |
| `reduce_miaobyte.cu` | `min_kernel` | 1 | [`minimumrows`](kernels.kv#L768) | 串行 | 并行版多线程更新同一位置，实测错误。 |
| `reduce_miaobyte.cu` | `prod_kernel` | 1 | [`productrows`](kernels.kv#L738) | 串行 | 并行原子乘中观察到正负零的位差。 |
| `reduce_miaobyte.cu` | `sum_kernel` | 1 | [`sumrows`](kernels.kv#L724) | 串行 | 原生并行原子加另测 3 次。有舍入反例。 |
| `vector_cuda.cuh` | `GridStrideLoopCopyKernel` | 1 | [`copyvector`](kernels.kv#L644) | 原生 | double 实例，132 个元素。 |

### `deepx-infer`

| 文件 | CUDA 入口 | 定义数 | KVLang 函数 | 原生对照 | 核对范围 |
| --- | --- | ---: | --- | --- | --- |
| `grouped.cuh` | `project` | 1 | [`projectpacked`](kernels.kv#L1364)、[`projection`](kernels.kv#L806) | 局部 | 实际入口 project<false>，矩阵按 4 位权重及共享指数打包。三行、32 列，5120 项里前 32 项非零域，校验 96 个结果。 |
| `packed_mla.cuh` | `attention` | 1 | [`attention`](kernels.kv#L924) | 仅交叉编译 | 带 sink 的在线归一化，5 个查询、7 个键、8 维。未执行异步拷贝、压缩索引和矩阵乘加。 |
| `packed_mla.cuh` | `cache_keys` | 1 | [`cachekeys`](kernels.kv#L959) | 局部 | 普通页，7 行重复扩到 512 维。原生对照用正负 1、单位增益、零转角，核对尾部 8 列。随机角度另比主机。 |
| `prefill.cu` | `bf16_input` | 1 | [`roundbrain`](kernels.kv#L1151) | 原生 | 131 个有限 float32 原始字，比较舍入后的 16 位编码。 |
| `prefill.cu` | `bf16_output` | 1 | [`expandbrain`](kernels.kv#L1162) | 原生 | 5×7 输入、输出行距 11，比较 32 位结果编码和行尾预填值。 |
| `prefill.cu` | `broadcast_latent` | 1 | [`broadcastlatent`](kernels.kv#L1288) | 局部 | 同卡 8 个目的区，各比较前 17 项。 |
| `prefill.cu` | `collapse_selected` | 1 | [`collapse`](kernels.kv#L1079) | 局部 | 5 个样本，4 路加权，校验每行 5120 列中的前 13 列。权重限定为 −1、0、1。 |
| `prefill.cu` | `gather_bf16` | 1 | [`gatherstripes`](kernels.kv#L1258) | 局部 | 8 次调用各写单卡缓冲区中的一条分片，拼接 3 行各 56 项。限量化无损的样本。 |
| `prefill.cu` | `local_history` | 1 | [`history`](kernels.kv#L1300) | 局部 | 7 个请求，每个检查 128 项窗口和计数，层号为 0，不读取压缩页。 |
| `prefill.cu` | `ordered_rms` | 1 | [`sumsquares`](kernels.kv#L784) | 局部 | 17×13 补零至 24×20480，小数与平方和均能用 float32 精确表示。核对平方和。 |
| `prefill.cu` | `pack_activations` | 1 | [`quantizeblocks`](kernels.kv#L1194)、[`gate`](kernels.kv#L1239) | 局部 | 直接比较未启用门控的 4 组 × 32 项量化数值。门控裁剪另比主机。 |
| `prefill.cu` | `quantize_mapped_engram` | 1 | [`decodeblocks`](kernels.kv#L1174)、[`quantizeblocks`](kernels.kv#L1194) | 局部 | 有限编码下选取重编码不改变数值的样本，比较打包结果的数值。未覆盖非数编码。 |
| `prefill.cu` | `route_counts` | 1 | [`histogram`](kernels.kv#L898) | 局部 | 137 个专家编号，比较前 8 个计数和报告，核对其余 376 项保持零。 |
| `prefill.cu` | `router_scatter` | 1 | [`scatterroutes`](kernels.kv#L1270) | 局部 | 选用 16 位路由写分支，11 行 × 8 个目的，每个比较前 7 项和未命中项。 |
| `prefill.cu` | `stage_index` | 1 | [`stageindex`](kernels.kv#L1316) | 局部 | 9 个组，用真实设备指针检查末行归属和被复制的页内容。单页，每组 128 行。 |
| `prefill.cu` | `unpack_mxfp8` | 1 | [`decodeblocks`](kernels.kv#L1174) | 局部 | 128 个有限 8 位编码、4 个共享指数，比较解包后的数值。排除非数编码和特殊指数。 |
| `routed.cuh` | `combine_bf16_rows` | 1 | [`combine`](kernels.kv#L1053) | 局部 | 共享项加 6 项，核对 7 行各前 5 列和逻辑编号顺序。 |
| `routed.cuh` | `expert_mma128` | 1 | [`expertprojection`](kernels.kv#L1034) | 仅交叉编译 | 只验证专家选择及投影的标量语义，未执行 128 行 Tensor Core 指令。 |
| `routed.cuh` | `expert_mma64` | 1 | [`expertprojection`](kernels.kv#L1034) | 仅交叉编译 | 只验证专家选择及投影的标量语义，未执行 64 行 Tensor Core 指令。 |
| `sample_prefix.cuh` | `draw` | 1 | [`draw`](kernels.kv#L984) | 局部 | 4 行、9 个有限分数，按分数排序、同分小编号优先，校验抽样和边界保护。未测超长词表。 |
| `sharded_dispatch.cuh` | `count` | 1 | [`ordinals`](kernels.kv#L1111)、[`histogram`](kernels.kv#L898) | 局部 | 768 个路由槽中 37 个有效样本，其余用独立编号。逐专家比较序号集合，不要求原子分配的先后顺序。 |
| `sharded_dispatch.cuh` | `emit` | 1 | [`emitrecords`](kernels.kv#L1127) | 局部 | 给定稳定序号，比较 37 条记录的来源行和权重，未验证跨设备地址。 |
| `sharded_dispatch.cuh` | `reset` | 1 | [`resetcounts`](kernels.kv#L1098) | 局部 | 核对 8×37 项、8 个样本计数，并检查原生 8×384 计数清零。 |
| `sharded_dispatch.cuh` | `scan` | 1 | [`prefix`](kernels.kv#L880) | 局部 | 比较 5×37 个行偏移和分块偏移，以及原生各分区的行总数。 |

### `kvlang`

| 文件 | CUDA 入口 | 定义数 | KVLang 函数 | 原生对照 | 核对范围 |
| --- | --- | ---: | --- | --- | --- |
| `_add.cu` | `_add` | 1 | [`addwords`](kernels.kv#L1) | 原生 | 双列 int64 相加，131 行含尾块。 |
| `_dot4.cu` | `_dot4` | 1 | [`dotfour`](kernels.kv#L9) | 原生 | 4 项双精度点积，逐项累加。 |
| `_fill4.cu` | `_fill4` | 1 | [`fillfour`](kernels.kv#L19) | 原生 | 4 个标量按位置写入，原生按值传参。 |
| `_relu.cu` | `_relu` | 1 | [`activate`](kernels.kv#L26) | 原生 | 就地更新。按本次长度特化 [+]float64，分别测 1、131、257。 |
| `cuda.cu` | `_prepare` | 1 | [`prepare`](kernels.kv#L37) | 原生 | 原生 float32 输出扩为 float64 比值，uint8 掩码逐字节。 |
| `cuda.cu` | `_scale` | 1 | [`scalemask`](kernels.kv#L50) | 原生 | float32 读入，uint8 掩码读写，长度只写一次。限定能精确表示的输入。 |
| `cuda.cu` | `_sum` | 1 | [`addwords`](kernels.kv#L1) | 原生 | 与 _add 使用相同数据，另装载独立的原生入口。 |

### `podperf`

| 文件 | CUDA 入口 | 定义数 | KVLang 函数 | 原生对照 | 核对范围 |
| --- | --- | ---: | --- | --- | --- |
| `occupy.cu` | `spin_kernel` | 1 | [`spin`](kernels.kv#L1980) | 设备专测 | 设备时钟扩展。0 和 4096 周期只比较条件写入的 sink，迭代数依赖调度。 |
| `roofline.cu` | `k_add` | 1 | [`add`](kernels.kv#L206) | 原生 | 33 组 float4，使用能精确表示的样本。 |
| `roofline.cu` | `k_copy` | 1 | [`copyvector`](kernels.kv#L644) | 原生 | 33 组 float4，使用能精确表示的样本。 |
| `roofline.cu` | `k_read` | 1 | [`fourlanes`](kernels.kv#L798) | 原生 | 131 组，每组横向相加 4 项。 |
| `roofline.cu` | `k_scale` | 1 | [`multiplyscalar`](kernels.kv#L254) | 原生 | 33 组 float4，使用能精确表示的样本。 |
| `roofline.cu` | `k_triad` | 1 | [`triad`](kernels.kv#L652) | 原生 | 33 组 float4，使用能精确表示的样本。 |
| `roofline.cu` | `k_write` | 1 | [`constant`](kernels.kv#L602) | 原生 | 33 组 float4，使用能精确表示的样本。 |

## 运行时生成的内核和训练算子

下面按仓库名升序列出额外对照。300 个 CUDA 入口来自这轮选定的生成配置。按 KVLang 函数名、设备符号名升序列出，每行最多 8 个符号，行内计数仅统计这一行。运行记录用 `设备符号=KVLang函数` 标识对应关系。在 117 执行的是两个独立程序，一侧是 `kernels.kv` 经 TVM 编译的设备代码，另一侧是各仓库的生成器产物。取样时允许补零、复制、裁切和重排数据，每个结果只代表相应的测试输入和比较范围。未枚举所有架构、形状、模板参数和可能的输入。

原生计算采用各自的数值格式，不能套用上面的双精度主机容差。整数、位编码和有精确预期的输出使用相等检查。一般单精度浮点使用相对容差 3 × 10⁻⁶、绝对容差 4 × 10⁻⁶。半精度注意力两项均为 10⁻³，半精度门控乘积分别为 5 × 10⁻³ 和 5 × 10⁻⁵。另有按指定精度舍入后再比较的量化与线性层样本。

### DeepX 的 64 个入口

取 `deepx` 的 `7e538e8` 工作树中 `rwkernel/tool/tilelang_forward.py` 的只读副本。表中 `decoder`、`draft`、`forward` 是三个设备模块，点号后为去掉开头下划线的入口名。

- `decoder` 的 38 个入口取自单层 Qwen3 形状，隐藏维度 512，词表 1024。上下文长度 512，分区注意力扩展为 2048，多请求调度使用 4 路。验证了量化权重、因果注意力、排序、抽样、约束、分叉和接受前缀。部分验证分支只测首行。分区注意力分别比较峰值、分母与特定通道的加权值，再独立检查合并三个分区的输出。
- `draft` 的 21 个入口使用隐藏维度 4096、词表 151936，覆盖旋转、缓存、融合、投影、历史、筛选与链式选词。对 `draft.attention`，每次重复相同的全部键值对至至少 8 项，在一次查询中保持归一化加权和不变。每组投影只测一段列，内积用 32 个有效分量，其他输入补零。门控投影另测 5 个有效分量。
- `forward` 的 5 个入口分别覆盖线性层、有激活的线性层、两层融合、保留中间激活的两层融合以及 131 项激活。线性层为 9 到 13，融合为 5 到 7 到 9。另检查中间激活与独立矩阵计算相符。

| KVLang 函数 | 入口数 | 实际运行的设备符号名 |
| --- | ---: | --- |
| [`accept`](kernels.kv#L1801) | 1 | `decoder.accept` |
| [`activate`](kernels.kv#L26) | 1 | `forward.relu` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `decoder.project`、`decoder.scores`、`decoder.verify_scores`、`draft.coefficients`、`draft.down`、`draft.fusion`、`draft.history`、`draft.output` |
| [`blockprojection`](kernels.kv#L2373) | 2 | `draft.project`、`draft.selection` |
| [`capturelayer`](kernels.kv#L1396) | 1 | `draft.capture` |
| [`causalattention`](kernels.kv#L2391) | 2 | `decoder.attention`、`draft.attention` |
| [`choose`](kernels.kv#L1827) | 1 | `draft.choose` |
| [`embedding`](kernels.kv#L2219) | 1 | `decoder.embedding` |
| [`emptyrequests`](kernels.kv#L1539) | 1 | `decoder.empty` |
| [`forkcache`](kernels.kv#L1497) | 1 | `decoder.fork` |
| [`greedy`](kernels.kv#L1676) | 2 | `decoder.greedy`、`decoder.verify_greedy` |
| [`linear`](kernels.kv#L824) | 2 | `forward.linear`、`forward.rectify` |
| [`linearpair`](kernels.kv#L858) | 2 | `forward.linearpair`、`forward.saved` |
| [`loadprompt`](kernels.kv#L1527) | 1 | `decoder.prefix` |
| [`masktokens`](kernels.kv#L1408) | 1 | `draft.mask` |
| [`mergeattention`](kernels.kv#L1616) | 1 | `decoder.merge_attention` |
| [`mergecandidates`](kernels.kv#L1717) | 2 | `decoder.merge`、`decoder.verify_merge` |
| [`mixrows`](kernels.kv#L1440) | 2 | `draft.mix`、`draft.residual` |
| [`nucleus`](kernels.kv#L1746) | 4 | `decoder.probabilities`、`decoder.sample`、`decoder.verify_probabilities`、`decoder.verify_sample` |
| [`partialattention`](kernels.kv#L1585) | 1 | `decoder.partition_attention` |
| [`penalize`](kernels.kv#L1641) | 2 | `decoder.penalize`、`decoder.verify_penalize` |
| [`projectresidual`](kernels.kv#L1458) | 2 | `decoder.attention_residual`、`decoder.feedforward_residual` |
| [`rankcandidates`](kernels.kv#L1692) | 4 | `decoder.rank`、`decoder.verify_rank`、`draft.merge`、`draft.shortlist` |
| [`remember`](kernels.kv#L1515) | 1 | `decoder.remember` |
| [`repeatsequence`](kernels.kv#L1819) | 1 | `decoder.repeat` |
| [`resetcounts`](kernels.kv#L1098) | 2 | `decoder.initialize`、`draft.initialize` |
| [`rotaryheads`](kernels.kv#L2606) | 3 | `decoder.rotary`、`draft.cache`、`draft.rotary` |
| [`schedule`](kernels.kv#L1557) | 1 | `decoder.schedule` |
| [`siluargument`](kernels.kv#L1476) | 2 | `decoder.silu_product`、`draft.silu_product` |
| [`squaregradients`](kernels.kv#L1854) | 6 | `decoder.attention_norm`、`decoder.feedforward_norm`、`decoder.final_norm`、`decoder.verify_norm`、`draft.final_norm`、`draft.normalize` |
| [`transition`](kernels.kv#L1783) | 3 | `decoder.constrain`、`decoder.transition`、`decoder.verify_constrain` |

### DeepX-Infer 的 231 个入口

在 `deepx-infer` 的 `9e7d008` 上用 `rwkernel.build sm75` 生成并编译。表中省略设备名的 `_kernel` 后缀。`cuobjdump` 共列出 244 个可启动符号，另外 12 个来自 NVIDIA CUB 库，1 个是已在静态清单核对的 `prefix_sampling::draw`。这 13 个符号不计入本表。以下按 KVLang 函数名升序解释取样范围。

- `blockprojection` 复用一个 8 × 32 乘 32 × 64 的算例，覆盖 132 个入口。包括混合、路由、词表、量化、成对和窄矩阵投影。只对照有效行列或首个分块，外层长维度补零。部分 8 位浮点权重限于可精确表示的 0、1、−1，少数输入准备入口只对照搬运结果。
- `causalattention` 检查长度 3 至 7 的因果窗口，头宽 64、128 或 256，取前 8 个有效分量，按原有缩放处理。`cachekeys` 另测旋转与头部准备。页表和间接地址由真实设备指针构造。
- `dispatchgroups` 检查 42 条路由记录，在单设备构造端点，比较路由、统计、目标地址与顺序。对照直接布局和 16、32、64 三种分块，未验证跨卡通信。
- `encodeindices` 覆盖每组 32 项的 4 位编码、指数与零的符号。`scorehistory` 计算 520 项候选分数。`rankcandidates` 复用排序结果验证从 520 项中选 512 项的边界。
- `historyattention` 保留 7 个有效历史位置，比较按 16 位短浮点格式舍入后的权重、归一化分母和投影结果。缓存写入还检查目标页和未命中位置。
- `projectpacked` 以打包的 4 位权重对照专家投影，取部分输入和输出通道。`selectexperts` 检查从 128 个候选中选 3 个以及扩至 384 个候选后选 6 个的分支。
- `streamweights` 保留 20 次行列交替归一化。其余入口包括残差、激活量化、嵌入、草稿准备、历史索引、抽样和多路组合。下表给出逐项对应关系。

| KVLang 函数 | 入口数 | 实际运行的设备符号名 |
| --- | ---: | --- |
| [`addresspairs`](kernels.kv#L2176) | 1 | `attention_positions` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `mixing_projection_1_1`、`mixing_projection_2_1`、`mixing_projection_3_1`、`mixing_projection_4_1`、`mixing_projection_4_2`、`mixing_projection_8_8`、`project_grouped_float8_1`、`project_grouped_float8_16_rows_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `project_grouped_float8_2`、`project_grouped_float8_3`、`project_grouped_float8_3_rows_2`、`project_grouped_float8_4`、`project_grouped_float8_4_rows_2`、`project_grouped_float8_5`、`project_grouped_float8_5_rows_2`、`project_grouped_float8_6` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `project_grouped_float8_6_rows_2`、`project_grouped_float8_7`、`project_grouped_float8_7_rows_2`、`project_grouped_float8_8`、`project_grouped_float8_8_rows_2`、`project_grouped_float8_8_rows_4`、`project_grouped_float8_9`、`project_grouped_float8_9_rows_2` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `project_narrow_1`、`project_narrow_4`、`project_narrow_8`、`project_pair_1`、`project_pair_16`、`project_pair_8`、`projection_1`、`projection_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `projection_8`、`projection_float16_e8m7_1`、`projection_float16_e8m7_4`、`projection_float16_e8m7_8`、`projection_signed8_1`、`projection_signed8_4`、`projection_signed8_8`、`quantized8_pairs_float16_1` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `quantized8_pairs_float16_2`、`quantized8_pairs_float16_3`、`quantized8_pairs_float16_4`、`quantized8_pairs_float32_1`、`quantized8_pairs_float32_2`、`quantized8_pairs_float32_3`、`quantized8_pairs_float32_4`、`quantized8_scalar_float16_1` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `quantized8_scalar_float16_4`、`quantized8_scalar_float32_1`、`quantized8_scalar_float32_4`、`quantized8_tensor_core_float16_16`、`quantized8_tensor_core_float16_32`、`quantized8_tensor_core_float16_64`、`quantized8_tensor_core_float32_16`、`quantized8_tensor_core_float32_32` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `quantized8_tensor_core_float32_64`、`router_projection_16_8`、`router_projection_1_1`、`router_projection_2_1`、`router_projection_3_1`、`router_projection_4_1`、`router_projection_5_1`、`router_projection_6_1` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `router_projection_7_1`、`router_projection_8_1`、`router_projection_8_4`、`vocabulary_input`、`vocabulary_partition_projection_10_4`、`vocabulary_partition_projection_11_4`、`vocabulary_partition_projection_12_4`、`vocabulary_partition_projection_13_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_partition_projection_14_4`、`vocabulary_partition_projection_15_4`、`vocabulary_partition_projection_16_4`、`vocabulary_partition_projection_17_4`、`vocabulary_partition_projection_18_4`、`vocabulary_partition_projection_19_4`、`vocabulary_partition_projection_1_1`、`vocabulary_partition_projection_20_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_partition_projection_21_4`、`vocabulary_partition_projection_22_4`、`vocabulary_partition_projection_23_4`、`vocabulary_partition_projection_24_4`、`vocabulary_partition_projection_25_4`、`vocabulary_partition_projection_26_4`、`vocabulary_partition_projection_27_4`、`vocabulary_partition_projection_28_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_partition_projection_29_4`、`vocabulary_partition_projection_2_1`、`vocabulary_partition_projection_30_4`、`vocabulary_partition_projection_31_4`、`vocabulary_partition_projection_32_4`、`vocabulary_partition_projection_3_1`、`vocabulary_partition_projection_4_1`、`vocabulary_partition_projection_5_1` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_partition_projection_6_1`、`vocabulary_partition_projection_7_1`、`vocabulary_partition_projection_8_4`、`vocabulary_partition_projection_9_4`、`vocabulary_projection_10_4`、`vocabulary_projection_11_4`、`vocabulary_projection_12_4`、`vocabulary_projection_13_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_projection_14_4`、`vocabulary_projection_15_4`、`vocabulary_projection_16_4`、`vocabulary_projection_17_4`、`vocabulary_projection_18_4`、`vocabulary_projection_19_4`、`vocabulary_projection_1_1`、`vocabulary_projection_20_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_projection_21_4`、`vocabulary_projection_22_4`、`vocabulary_projection_23_4`、`vocabulary_projection_24_4`、`vocabulary_projection_25_4`、`vocabulary_projection_26_4`、`vocabulary_projection_27_4`、`vocabulary_projection_28_4` |
| [`blockprojection`](kernels.kv#L2373) | 8 | `vocabulary_projection_29_4`、`vocabulary_projection_2_1`、`vocabulary_projection_30_4`、`vocabulary_projection_31_4`、`vocabulary_projection_32_4`、`vocabulary_projection_3_1`、`vocabulary_projection_4_1`、`vocabulary_projection_5_1` |
| [`blockprojection`](kernels.kv#L2373) | 4 | `vocabulary_projection_6_1`、`vocabulary_projection_7_1`、`vocabulary_projection_8_4`、`vocabulary_projection_9_4` |
| [`cachekeys`](kernels.kv#L959) | 6 | `prepare_heads128_float16`、`prepare_heads128_float32`、`prepare_heads256_float16`、`prepare_heads256_float32`、`prepare_heads64_float16`、`prepare_heads64_float32` |
| [`capturestreams`](kernels.kv#L2132) | 1 | `capture_streams` |
| [`causalattention`](kernels.kv#L2391) | 8 | `attention128_float16_2`、`attention128_float16_8`、`attention128_float32_1`、`attention256_float16_1`、`attention256_float32_1`、`attention64_float16_1`、`attention64_float32_1`、`draft_attention` |
| [`causalattention`](kernels.kv#L2391) | 1 | `flash_attention` |
| [`choose`](kernels.kv#L1827) | 1 | `draft_chain` |
| [`collapse`](kernels.kv#L1079) | 1 | `collapse_streams` |
| [`combine`](kernels.kv#L1053) | 5 | `combine_balanced_1`、`combine_balanced_4`、`combine_experts_1`、`combine_experts_4`、`reduce_experts` |
| [`dispatchgroups`](kernels.kv#L2485) | 8 | `dispatch_balanced`、`dispatch_balanced_tiled_16`、`dispatch_balanced_tiled_32`、`dispatch_balanced_tiled_64`、`dispatch_draft_groups`、`dispatch_experts`、`dispatch_experts_tiled_16`、`dispatch_experts_tiled_32` |
| [`dispatchgroups`](kernels.kv#L2485) | 1 | `dispatch_experts_tiled_64` |
| [`draftconfidence`](kernels.kv#L2286) | 1 | `draft_confidence` |
| [`embedding`](kernels.kv#L2219) | 3 | `embedding_float16_e8m7`、`embedding_float32`、`embedding_quantized8` |
| [`encodeindices`](kernels.kv#L2535) | 3 | `encode_index_queries_16`、`encode_index_queries_4`、`store_index_keys` |
| [`expandstreams`](kernels.kv#L2066) | 3 | `collapse_draft`、`expand_and_collapse_streams`、`expand_streams` |
| [`gate`](kernels.kv#L1239) | 4 | `routed_activation_float32`、`shared_activation`、`silu_multiply_float16`、`silu_multiply_float32` |
| [`greedy`](kernels.kv#L1676) | 4 | `greedy_tokens`、`merge_vocabulary`、`predict_tokens`、`vocabulary_candidate` |
| [`historyattention`](kernels.kv#L2438) | 6 | `project_history_1`、`project_history_2`、`project_history_4`、`project_history_8`、`project_history_8_paired`、`shared_attention` |
| [`injectmemory`](kernels.kv#L2091) | 1 | `inject_engram` |
| [`markovbias`](kernels.kv#L2268) | 2 | `markov_bias_1`、`markov_bias_8` |
| [`mixrows`](kernels.kv#L1440) | 1 | `convolution` |
| [`normalizerows`](kernels.kv#L1420) | 8 | `cache_indexed`、`cache_replicated_attention_input`、`cache_shared`、`distribute_queries`、`normalize_compressed_projection`、`normalize_draft`、`normalize_projection_1280`、`normalize_projection_512` |
| [`normalizerows`](kernels.kv#L1420) | 4 | `normalize_projection_5120`、`store_draft_keys`、`store_replay_source`、`store_replicated_replay_source` |
| [`nucleus`](kernels.kv#L1746) | 2 | `draw_token`、`token_weights` |
| [`penalize`](kernels.kv#L1641) | 1 | `penalize_tokens` |
| [`prepareanchors`](kernels.kv#L2235) | 1 | `prepare_draft_inputs` |
| [`projectpacked`](kernels.kv#L1364) | 4 | `routed_down_1`、`routed_down_2`、`routed_gate_up_1`、`routed_gate_up_2` |
| [`quantizeblocks`](kernels.kv#L1194) | 5 | `distribute_experts`、`gather_projection`、`index_draft_history`、`quantize_activation`、`quantize_engram` |
| [`rankcandidates`](kernels.kv#L1692) | 5 | `draft_final`、`draft_merge`、`draft_shortlist`、`order_tokens`、`select_index_rows` |
| [`scorehistory`](kernels.kv#L2150) | 1 | `score_index_history` |
| [`selectexperts`](kernels.kv#L2321) | 2 | `route_draft`、`route_experts` |
| [`squaregradients`](kernels.kv#L1854) | 3 | `capture_residual`、`residual_normalization_float16`、`residual_normalization_float32` |
| [`streamweights`](kernels.kv#L1996) | 1 | `mix_coefficients` |
| [`sumsquares`](kernels.kv#L784) | 1 | `mixing_squared_norm` |

### DeepX-RWKernelCompiler 的 5 个 CUDA 入口和 1 个 Triton 入口

在 `deepx-rwkernelcompiler` 的 `e5c6df9` 上比较 `kernel_tilelang.py` 与 `kernel_triton.py`。从 9 到 13 的线性层填充为 64 × 32 乘 32 × 64，重复 64 行并验证尾列为零。每个 TileLang 实例原名都是 `main_kernel`，为同时装入一个设备模块，分别重命名为表中点号后加前缀 `_` 的符号。Triton 的 `_kernel` 固定一种分块，运行无激活、整流、正态分布激活和自门控四种分支，`silu` 和 `swish` 取相同分支。

| KVLang 函数 | 入口数 | 实际运行的设备符号名 |
| --- | ---: | --- |
| [`linear`](kernels.kv#L824) | 5 | `activated.gelu`、`activated.plain`、`activated.relu`、`activated.silu`、`activated.swish` |

- 原始 Triton 半精度输入在此组合下触发 `Unsupported conversion from f16 to f16`。改为以 `float32` 传入可精确表示的测试数据，保留原内核写回前的半精度转换。TileLang 使用 `float16` 输入和 `float32` 累加。
- 当前 KVLang 缺少直接的误差函数原语。`linear` 使用正态分布积分的 128 项递推和初项，绝对值达到 9 时按尾部饱和。输出转为半精度后，线性和整流分支要求完全相等，其他分支允许相对差 10⁻³、绝对差 10⁻⁶。三轮中 Triton 的最大绝对差为 约 5.96 × 10⁻⁸。

### KernelAgent 的 16 个 Triton 入口

`kernelagent` 的 `db5b735` 中，每项都运行 `optimized.py` 和 `triton_baseline.py` 的前向与反向入口。按 KVLang 函数名升序排列。每轮两套实现合计比较 568 个结果，允许相对差 2 × 10⁻⁶、绝对差 4 × 10⁻⁶。三轮实测最大绝对差约 3.53 × 10⁻⁶。

| KVLang 函数 | 训练算子目录 | 每套实现的比较元素数 | 中心差分检查数 |
| --- | --- | ---: | ---: |
| `categoricalloss` | `cross_entropy` | 36 | 32 |
| `gatedgradients` | `swish_gated_linear_unit` | 96 | 64 |
| `layergradients` | `layer_normalization` | 80 | 40 |
| `squaregradients` | `root_mean_square_normalization` | 72 | 40 |

另外在编译出的 KVLang 设备程序上对输入和权重做中心差分，每轮 176 个位置，扰动量 2⁻¹⁶，三轮最大绝对差 4.98 × 10⁻¹⁰，阈值 10⁻⁸。这里的反向公式由 KVLang 源程序给出，自动生成反向图仍需独立实现。

### KVTorch 的内嵌 CUDA

`kvtorch` 的 `e570edf` 在 `benchmarks/video_hd/pixel.h` 内提供 `sample`。以缩放系数 2 分别运行平面和交错色度布局，对照 `pixelplanar`、`pixelinterleaved` 的首行 320 项。原生输出为 `uint8`，按数值对照。这两次启动已计入每轮 93 项原生 CUDA 比较。

## 复现

先按 [README](README.md) 准备本次修改后的 KVLang 构建产物、`host` 和 `packages`。从 `kvlang/workspace/676/tvm` 执行。以下第一条覆盖所有 KVLang 样本及 KVLang 仓库内 7 个原生入口，第二条单独复现求和反例。

```sh
output=$(mktemp -d)
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/default" --native
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/order" --ordering
```

运行单个用例时可在 `sweep.py` 后加函数名，例如 `transport_float32` 或 `sumrows`。日志中普通结果行依次为函数名、逻辑并行数、输出元素数、有位差的元素数、最大绝对差。`verified` 行依次为主机对照函数数、仅设备函数数、总元素数、有位差的元素数和最大绝对差。输出目录保存 `kernels.tir`、`kernels.cu`、`kernels.cubin`，顺序实验的文件名前缀为 `ordering`。

### 直接验证一个元素的读取

以下命令为每种类型直接调用一次 `ndarray/_at`，同时对照输入、解释器和 GPU 结果。保留上面的 `host`、`packages`。

```sh
host="$host" packages="$packages" python3 -B - <<'PY'
import argparse
import base64
import os
import sweep
names = {f"first_{kind}": kind for kind in sweep.FORMATS}
source = "\n".join(f"def {name}(*[1]{kind} #pattern) -> (*{kind} #result) {{ *result = ndarray/_at(*pattern, 0) }}"
                   for name, kind in names.items())
options = argparse.Namespace(host=os.environ["host"], packages=os.environ["packages"], seed=676, functions=list(names),
                             native=False, external=None, triton=None, tilelang=None)
plans = []
expected = {}
with sweep.layout(source) as (handle, space, connection):
    for name in names:
        slots, rows, arrays = sweep.read_function(handle, name)
        parameters = sweep.parameters_for(slots, 1)
        expected[name] = sweep.reference(space, connection, name, parameters, options.seed, True)
        assert expected[name]["result"] == base64.b64decode(parameters["*[0,-1]"]["data"])
        plans.append(sweep.lower(name, rows, parameters, arrays))
result = sweep.evaluate(options, plans)
for plan in plans:
    name = plan["name"]
    assert sweep.verify(plan, expected[name], result["outputs"][name]) == (1, 0, 0)
print(result["device"], len(plans), "direct one-element reads, bitwise equal")
PY
```

### 加入同级仓库的原生对照

在 macOS 的 Bash 或 Zsh 中从同一目录执行。涉及 `deepx` 的旧版头文件以及 `deepx-cpu-compute` 的 `authors.hpp`。仅向设备主机的独立临时目录传送源码。为了让旧头文件可以单独编译，临时前置声明两个模板，提取可在 `sm_75` 上工作的函数体。以下命令固定对应本次设备，依赖 `nvcc`、`cuobjdump` 和 `c++filt`。

```sh
external=$(ssh "$host" 'mktemp -d /tmp/kvlang-native.XXXXXXXX')
(cd ../../../.. && tar --no-xattrs -cf - deepx-compute-cuda/src deepx/oldhreo/executor/deepx-core/include \
  deepx-cpu-compute/src/deepx/tensorfunc/authors.hpp \
  deepx-infer/rwkernel/{common/sample_prefix.cuh,sm80/{prefill.cu,packed_mla.cuh,sharded_dispatch.cuh,deepseek_v41/{grouped,routed}.cuh}} \
  podperf/cli/occupy/occupy.cu podperf/precheck/precheckgpu/roofline.cu kvtorch/benchmarks/video_hd/pixel.h) | ssh -T "$host" "cd '$external' && tar -xf -"
ssh -T "$host" "cd '$external' && bash -s" <<'BUILD'
set -e
export PATH=/usr/local/cuda/bin:$PATH
cat > declarations.hpp <<'HEADER'
#include "deepx/dtype.hpp"
namespace deepx { template<Precision> struct PrecisionWrapper; template<typename> struct to_tensor_type; }
HEADER
for unit in elementwise_miaobyte_{basic,compare,sin,sqrt} init_miaobyte changeshape_miaobyte reduce_miaobyte
do
  nvcc -std=c++17 -arch=sm_75 -I deepx-compute-cuda/src -I deepx-cpu-compute/src \
    -I deepx/oldhreo/executor/deepx-core/include -include declarations.hpp \
    -dc "deepx-compute-cuda/src/deepx/tensorfunc/$unit.cu" -o "$unit.o"
  nvcc -arch=sm_75 -dlink -cubin "$unit.o" -o "$unit.cubin"
  echo "$unit"
done
{
  printf '%s\n' '#include "deepx/tensorfunc/cuda.hpp"' '#include "deepx/tensorfunc/vector_cuda.cuh"' 'template __global__ void deepx::tensorfunc::GridStrideLoopCopyKernel<double>(const double*, double*, int);' 'extern "C" {'
  sed -n '/^__global__ void k_copy/,/^static const char \*BW_KINDS/{ /^static const char \*BW_KINDS/!p; }' podperf/precheck/precheckgpu/roofline.cu
  sed -n '/^__global__ void spin_kernel/,/^}/p' podperf/cli/occupy/occupy.cu
  printf '%s\n' '}' '#define __CUDACC_RTC__' '#include "kvtorch/benchmarks/video_hd/pixel.h"'
} > comparison.cu
nvcc -std=c++17 -arch=sm_75 -I deepx-compute-cuda/src -cubin comparison.cu -o comparison.cubin
{
  echo '#include "deepx-infer/rwkernel/common/sample_prefix.cuh"'
  sed '/^#include "packed_mla.cuh"/d' deepx-infer/rwkernel/sm80/prefill.cu
  sed -n '/^__global__ void combine_bf16_rows/,/^}/p' deepx-infer/rwkernel/sm80/deepseek_v41/routed.cuh
  echo 'namespace packed_mla { using bf = __nv_bfloat16;'
  sed -n '/^__device__ .*float2 rotate(/,/^}/p; /^__global__ void cache_keys/,/^}/p' deepx-infer/rwkernel/sm80/packed_mla.cuh
  echo '}'
  echo '#include "deepx-infer/rwkernel/sm80/deepseek_v41/grouped.cuh"'
  echo 'template __global__ void grouped_mxfp4::project<false>(const uint64_t*, const void*, float*, float*);'
} > inference.cu
nvcc -std=c++17 -arch=sm_75 -I deepx-infer/rwkernel/sm80 -cubin inference.cu -o inference.cubin
{
  echo '#include "deepx-infer/rwkernel/sm80/prefill.cu"'
  sed '/^static int project_mma_tiles/,$d' deepx-infer/rwkernel/sm80/deepseek_v41/routed.cuh | sed '$d'
  echo 'template __global__ void expert_mma64<false,false>(void*,const uint64_t*,const int*,const uint4*,int,int);'
  echo 'template __global__ void expert_mma128<false,false>(void*,const uint64_t*,const int*,const uint4*,int);'
} > ampere.cu
nvcc -std=c++17 -arch=sm_80 -cubin ampere.cu -o ampere.cubin
cuobjdump --dump-elf-symbols ampere.cubin | grep STT_FUNC | awk '{print $NF}' | c++filt | grep -E 'packed_mla::attention|expert_mma64|expert_mma128'
BUILD
```

### 加入动态生成的 CUDA 和 Triton 对照

接着使用上一步的 `external`。117 已有 PyTorch 2.7.1+cu126、Triton 3.3.1 和 NumPy 2.2.6。TileLang 自带一份 TVM，此处在单独的 Python 搜索路径中运行。以下参数从各仓库取一组能在本机编译的配置。草稿与解码的多个同名设备辅助函数用命名空间隔离，五种线性层配置的设备符号分别重命名，计算代码保留原样。

```sh
tile=$(ssh "$host" 'mktemp -d /tmp/kvlang-tile.XXXXXXXX')
(cd ../../../.. && tar --no-xattrs -cf - kernelagent/kernelagent/training_operators/{cross_entropy,layer_normalization,root_mean_square_normalization,swish_gated_linear_unit}/{optimized,triton_baseline}.py \
  deepx-rwkernelcompiler/deepx_op_gpukernelcompiler/kernel_triton.py) | ssh -T "$host" "cd '$external' && tar -xf -"
git -C ../../../../deepx-infer archive HEAD rwkernel | ssh -T "$host" "cd '$external' && tar -xf -"
(cd ../../../.. && tar --no-xattrs -cf - deepx/rwkernel/tool/tilelang_forward.py deepx-rwkernelcompiler/deepx_op_gpukernelcompiler/kernel_tilelang.py) | ssh -T "$host" "cd '$external' && tar -xf -"
ssh -T "$host" "cd '$external' && tile='$tile' packages='$packages' bash -s" <<'GENERATE'
set -e
python3 -m pip install --disable-pip-version-check --only-binary=:all: --no-deps --target "$tile" \
  tilelang==0.1.16 apache-tvm-ffi==0.1.12 z3-solver==4.15.4.0 torch-c-dlpack-ext==0.1.5 \
  cloudpickle==3.1.3 ml-dtypes==0.7.0 psutil==7.2.2 tqdm==4.70.2
export LD_LIBRARY_PATH="$packages/nvidia/cu13/lib:/usr/local/cuda/lib64:$LD_LIBRARY_PATH"
export PATH=/usr/local/cuda/bin:$PATH CUDA_HOME=/usr/local/cuda
export PYTHONPATH="$tile:$PWD" TVM_FFI_DISABLE_TORCH_C_DLPACK=1
python3 -B -c 'import tilelang;print(tilelang.__version__)'
python3 -B -m rwkernel.build sm75 generated.cu
root="$tile/tilelang"
nvcc -arch=sm_75 -O3 -std=c++17 -I"$root/src" -I"$root/3rdparty/cutlass/include" -cubin generated.cu -o generated.cubin
python3 -B - <<'PY'
import re, runpy
from pathlib import Path
api = runpy.run_path("deepx/rwkernel/tool/tilelang_forward.py")

def source(group, lanes=1, context=512):
    draft = group == "draft"
    geometry = api["DecoderGeometry"]("qwen3", 1, 4096 if draft else 512, 12288 if draft else 1024,
        32 if draft else 4, 8 if draft else 2, 128, 1000000, False, (), vocabulary=151936 if draft else 1024,
        context=context, lanes=lanes, draft=api["DFlash2"](Path(".")) if draft else None)
    definitions = api[group + "_definitions"](geometry, api[group + "_operations"](geometry))
    return {name.rsplit('/_', 1)[1]: code for name, code in definitions}

decoder = source("decoder")
decoder.update({name: code for name, code in source("decoder", context=2048).items() if name not in decoder})
decoder.update({name: code for name, code in source("decoder", lanes=4).items() if name not in decoder})
for group, functions in (("draft", source("draft")), ("decoder", decoder)):
    includes = sorted(set(re.findall(r"^#include .+$", "\n".join(functions.values()), re.M)))
    units = [f"namespace unit_{name} {{\n{code}\n}}" for name, code in functions.items()]
    Path(group + ".cu").write_text("\n".join(includes + units))
    print(group, len(units))

sources = []
for name, factory, parameters in (("linear", "linear", (9, 13, False)), ("rectify", "linear", (9, 13, True)),
                                  ("linearpair", "linear_relu_linear", (5, 7, 9, False)),
                                  ("saved", "linear_relu_linear", (5, 7, 9, True)), ("relu", "relu", (131,))):
    sources.append(api["lower_operator"](name, api[factory], parameters, "sm_75")[1])
Path("forward.cu").write_text("\n".join(sources))
print("forward", len(sources))

program = runpy.run_path("deepx-rwkernelcompiler/deepx_op_gpukernelcompiler/kernel_tilelang.py")
sources = []
for activation in (None, "relu", "gelu", "silu", "swish"):
    compiled = program["make_linear_kernel"](activation)(64, 64, 32, 64, 64, 32)
    sources.append(compiled.get_kernel_source().replace("main_kernel", "_" + (activation or "plain")))
Path("activated.cu").write_text("\n".join(sources))
PY
for group in activated decoder draft forward; do
  nvcc -std=c++17 -arch=sm_75 --fmad=false -I"$tile/tilelang/src" -I"$tile/tilelang/3rdparty/cutlass/include" -cubin "$group.cu" -o "$group.cubin"
done
for module in activated decoder draft forward generated; do
  echo "$module"
  cuobjdump --dump-elf-symbols "$module.cubin" | awk '/STT_FUNC.*STO_ENTRY/{print $NF}' | c++filt | wc -l
done
GENERATE
```

按动态长度递增复现三轮对照。每轮重新生成设备二进制，保留独立产物。去掉 `--tilelang "$external"` 和 `--triton "$external"` 可只执行上一节的静态对照。全量验证时，生成代码中已识别的项目入口只要有未运行项就报错。

```sh
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/676" --native --external "$external" --tilelang "$external" --triton "$external" --seed 676 --dynamic 1
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/708" --native --external "$external" --tilelang "$external" --triton "$external" --seed 708 --dynamic 131
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/709" --native --external "$external" --tilelang "$external" --triton "$external" --seed 709 --dynamic 257 --fresh
```
