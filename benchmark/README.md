# kvlang benchmark

## 从源码运行到输出

在仓库根目录构建。`KVSPACE_SRC` 指向 KVSpace 源码目录。`make runtimec3` 同时构建解释器库和宿主程序 `bin/kvlang`。

```sh
make layout runtimec3 KVSPACE_SRC="$KVSPACE_SRC"
cargo build --manifest-path v9/Cargo.toml
python3 benchmark/run.py --no-write
python3 benchmark/run.py --no-write --no-publish
```

第 5 版基准为每个规模创建独立的共享内存 KVSpace。layout 登记计算与宿主内核的源码、签名和编译器，随后读取该规模的 kvlang 程序。v9 从 `/lib` 编译下表列出的函数。`--no-publish` 仍生成机器码，但不写入 KVSpace。在新建的空间中，这一轮全部由解释器执行。

`kvlang run` 从 `/lib/test` 创建虚拟线程。`iops` 可以整段调用编译后的 `_iops`。`fib` 和 `nq` 仍保留递归栈帧，只将辅助函数编译成内核。十个程序均从原始 `test()` 打印结果、纳秒耗时和规模。每种执行方式各有 30 组结果，逐组与 Python、Rust、C 对照。手动分步执行与断点接续见 [v9 运行数据](../v9/docs/runtime-data.md#编译完整计算函数)。

## #676 的融合检查

构建 layout 和 v9 后，在仓库根目录运行 `python3 benchmark/run.py --check-fusion`。可用 `-k quicksort` 只检查快速排序。命令为每个规模单独建立临时 KVSpace，先布局完整程序，再从 `/lib` 编译 `FUSION_TARGETS` 列出的函数。检查覆盖 10 个程序、30 组输入和 42 次编译，不计时、不写历史快照。

`test` 包含两次 `time/_now()`，先读开始时间，执行被测代码，再读结束时间并计算差值，最后打印。两次时钟读取可能返回不同值，不能被合并、删除或移过被测代码。当前 v9 遇到时钟调用会拒绝整段编译。实际测量机器码开销时，C 宿主用 `clock_gettime(CLOCK_MONOTONIC, …)` 计时。

第 4 版中，`prime_sieve` 的四份实现都在计时前准备结果空间，在计时段内按顺序保存质数，结束后统一输出。输入规模和打印内容保持不变。其他程序也调整了函数边界，结果与旧版分开比较。

下表按基准名排序。数组、映射和字符串操作通过 KVSpace 槽位执行。当前 v9 只融合表中列出的计算函数。`nq` 的四个输入依次为 0、0、0 和棋盘宽度对应的低位掩码，例如六皇后使用 63。融合检查只验证指定函数，完整程序另由上面的命令验证。

| 基准 | 可编译的计算 | 融合范围 |
| --- | --- | --- |
| `binary_search` | `record_match` | 命中后同时更新命中数和下标之和 |
| `binary_trees` | `expand_node` | 两个子节点编号、深度和栈位置 |
| `fib` | `fibonacci_arguments` | 递归前的两个参数 |
| `hash_table` | `advance_hash`、`record_hit` | 乘法散列和下一个下标，命中后的计数与求和。取模和查表保留在外层 |
| `iops` | `increment_counters`、`iops` | 单步自增与包含整个循环的入口 |
| `k_nucleotide` | `count_nucleotide` | 读出字符频次后同时更新频次和位置 |
| `matmul` | `matrix_offsets` | 仅在计时前计算两个初始化下标。浮点乘加尚未编译 |
| `nqueens` | `finish_placement` | 回溯后清除已选位并累加解数。选中的位必定为 1，减去该位与异或等价 |
| `prime_sieve` | `advance_candidate`、`prime_sieve` 内的试除循环 | v9 自动提取带 `break` 的内层循环。外层解释执行，质数写入数组后由 `advance_candidate` 更新候选数和总数 |
| `quicksort` | `split_partition`、`partition_bounds` | 前者展开后者，单个入口同时给出枢轴位置、两个分区边界和两个栈位置 |

## #676 的 CPU 调用实验

第 3 版基准把 `iops` 和 `nqueens` 的累加移到局部变量，最终结果只写出一次。`iops` 的两次自增独立为 `increment_counters`。规模和最终结果不变。调用次数和参数访问方式已改变，耗时与此前快照分开看。

按 [v9 本地 C 验收](../v9/docs/runtime-data.md#本地-c-验收) 构建 layout、v9、runtimec3 和本地 C 驱动 `workspace/676/launchrwkernel.c`，然后在仓库根目录运行下面的命令。每个规模第一轮用于预热，取随后五轮各列的中位数。

```sh
(
  set -eu
  directory=$(mktemp -d)
  trap 'rm -rf "$directory"' EXIT
  for rounds in 500 1000 2000; do
    store="shm://$directory/library-$rounds"
    sed "s/__SCALE__/$rounds/g" benchmark/cases/iops/iops.kv | bin/kvlanglayout /dev/stdin "$store"
    v9/target/debug/v9 compile "$store" /lib/increment_counters
    for trial in 0 1 2 3 4 5; do
      build/runtimec3/launchrwkernel "$store" --benchmark "$rounds"
    done
  done
)
```

三列依次为解释调用、逐次调用编译入口、每批 256 行的编译入口调用。单位为每组计数器每轮的平均纳秒数。C 驱动从 256 组 `(0, 1)` 开始，上一轮输出作为下一轮输入，逐组校验 `(N, N+1)`。计时包含参数数组切换和对应的调用检查，排除布局、编译、首次装载和结果校验。这组计时由 C 驱动外层循环，单独测量编译循环体的调用开销。完整的 `_iops` 由融合检查和 C 验收单独验证。此实验不写入整程序的历史结果。

## 跨语言基准

kvlang 与 Python / Rust / C 的跨语言性能基准。每个 case 是同一算法的**四份逻辑等价实现**，
规模阶梯冻结、跨版本可比，用于量化 kvlang 解释执行模型（每操作一次 KV 往返）相对原生/脚本语言的
常数因子，并**跨版本追踪 kvlang 自身的性能演进**。

以下两代历史数据采用不同的执行模型。第 5 版的数据也应单独比较。

> - `v0.3.30` 及更早——**c2 + JIT**（`--kvlang-bin` 默认 `bin/byteseek`，内嵌 `libkvlang_runtimec2`）；
> - `v0.3.31` 起——**runtimec 解释器**（`--kvlang-bin` 默认 `bin/kvlangrun`，纯解释、无 JIT）。
>
> 换代点在 **30/31 之间**，不是 31/32。判据是 `benchmark/run.py` 里 `--kvlang-bin` 的默认值：
> `git show v0.3.30:benchmark/run.py` 指向 `bin/byteseek`，`v0.3.31` 起指向 `bin/kvlangrun`，
> 且 `v0.3.31` 树里已有 `runtimec/tools/kvlangrun.c`。实测 `v0.3.31 vs v0.3.30` 中位数 **25.6×**，
> 那才是换代量级；`v0.3.32 vs v0.3.31` 中位数 **1.68×**，是**同一代内的退化**，不是换代。
>
> 分界点写成 `v0.3.32` 而不是 `v0.3.33`，是因为 **`v0.3.32` 这个 tag 被重打过**：
> 旧树上的 `v0.3.32` 从未产出过可用的 release 与 CSV，用户裁定把新树直接标成 `v0.3.32`，
> 不再引入 `v0.3.33`。因此 **只认 `version` + `commit` 两列**——同是 `v0.3.32`，commit 不同
> 就是不同的树；`results/` 里没有旧的 `v0.3.32` 行，不存在同号歧义。
>
> 同一个 `(cpu, case, input)` 跨这两段**不可直接比较**，耗时差里既有实现进步也有执行模型换代。
> 分代比较只在段内做；要跨代，须注明两行的版本落在哪一侧。

当前运行器只使用 `shm://`。`kvlang_fs` 和 `kvlang_redis` 两列用于读取历史快照。Python、Rust、C 各自编译或直接运行同一规模的基线。

> **冻结契约（可比性的前提）**：case 一经纳入，其四语言实现代码与**规模阶梯**即**永久冻结**，
> 后续任何 kvlang 版本迭代都**不得改动** `cases/**/*.{kv,py,rs,c}` 的逻辑，也不得改动 `run.py`
> 里该 case 的 `SWEEP` 规模点——唯有代码不变、规模点不变，`results/` 里跨时间同一 `(case,input)`
> 的耗时序列才真正可比。要压新维度就**加新 case**、要加规模点只**往阶梯尾部追加**（勿动已有点），
> 绝不改旧值。（修 bug 导致输出变化视同新基线，须在提交信息里显式声明并从该版本起断代对比。）

## 输入规模阶梯（sweep）

每个 case 不再只跑单一规模，而是沿一串规模点（`run.py` 的 `SWEEP`）依次放大，**逐点落一行**
（`input` 列记该点规模，如 `N=64`、`depth=6`、`rep=5`），从而看清耗时随输入的增长曲线。
规模经两条通道注入同一份逻辑等价代码，**四语言在每个规模点仍逐字节一致**：

- **kvlang**：源码里规模写作占位符 `__SCALE__`，`run.py` 按规模点文本替换后落临时文件再跑
  （kvlang 无「脚本读环境变量」的 builtin，`input` 只读 stdin，故走占位符）。
- **Python / Rust / C**：源码从环境变量 `BENCH_SCALE` 读规模（`os.environ` / `std::env::var` /
  `getenv`），`run.py` 每个规模点设一次环境变量、跑同一份未改写的源码（编译与规模无关）。

上限刻意放低，确保三后端全量约 **1 小时**内跑完（v0.2.5 每操作一次 KV 往返、常数因子仍大；
这是现阶段现状，后续版本会持续压低，规模点保持冻结才能逐版本量出加速）。

## case 集

八个经典算法各压一个语言层维度，另加两个 kvlang 架构地板参考。
每个 case 规模写死、跨版本可比，选让 kvlang 单次 ~2–3s（shm）的规模。

| case | 维度 | 关注 |
|------|------|------|
| `nqueens` | 递归 + 整数位运算 + 分支 | 位掩码回溯，`occ ^ all` 求可用列、`0-avail` 取最低位 |
| `fib` | 调用 / 帧寻址深度 | naive 递归，key 长度随深度增长（对齐 #116） |
| `quicksort` | 数组访问 + 递归 | 显式栈迭代 Lomuto 分区，LCG 造数；待排数组与显式栈都落**单个 compact XValue**（`[N]int64`） |
| `binary_search` | 有序表折半 | int 键映射作数组，逐次二分求和 |
| `binary_trees` | 内存分配 + 指针/引用 | L/R 子结点映射建满树，遍历栈跟随指针计数 |
| `hash_table` | 哈希表增删查 | Knuth 乘法散列，插入 + 查找求和 |
| `matmul` | 浮点运算 + 循环优化 | 稠密方阵乘三重循环，float64 校验和 ×1e6 精确对齐；矩阵落**单个 compact XValue**（`[N,N]float64`，storetype=ARRAYND） |
| `k_nucleotide` | 字符串 + 哈希表 | 逐字符 `ord` 入哈希表统计碱基频次 |
| `iops` | 最小寻址单元往返地板价 | 单 key 读-改-写 `a=a+1`，per-op 延迟（对齐 #204，参考基线） |
| `prime_sieve` | 计算 / 控制流密集 | 嵌套 `while` + 取模，O(n²) 内层迭代（参考基线） |

kvlang 的性能瓶颈是「PC/帧/局部全落 KV 树、每步一次往返」的架构本质（见 kvlang#194 #204 #116），
不是某个热点函数；`iops`/`prime_sieve` 单独隔离出这条地板价，其余八例是跨语言等价算法对照。

## 运行

`-k` 按案例名筛选，`--repeat` 指定每个规模的采样次数，默认取三次中的最小值。`--no-write` 只显示结果，`--show` 读取历史快照。`--kvlang-bin` 可以指定其他位置的 `kvlang`。基线依赖 `python3`、`rustc`、`gcc`。

## 计时约定

每份实现在功能输出之后打印一行 `__bench_ns: <整数纳秒>`，计时区间包住核心计算调用；
kvlang 那份再打印一行 `__bench_input: <规模>`（算法输入，与语言无关，只此一份被采纳，落 csv 的 `input` 列）。
runner 用正则取这两行，其余 stdout 为功能输出，用于**校验四语言输出逐字节一致**
（`valid` 列）——不一致说明某实现逻辑跑偏，该行数据不可信。

- kvlang 使用两次 `time/_now()` 的差值。宿主读取单调时钟，计时区间包含首次装载和调用，布局、编译和打印都在区间外。
- Python：`time.perf_counter_ns()`
- Rust：`std::time::Instant`
- C：`clock_gettime(CLOCK_MONOTONIC)`

**原生编译优化档**（落 csv 的 `native_opt` 列）：`gcc -O1` / `rustc -C opt-level=1`；python 解释执行无编译期优化。
刻意**避开 -O2/-O3**：它们会把无外部副作用的循环闭式折叠/消除——`iops` 的 `a+=1` 在 `gcc -O2` 下
2000 次循环塌成常量赋值（88ns，纯失真），`-O1` 则保留真实工作量（761ns）。这不是让基线"跑得慢"，
而是让原生耗时**真实反映算法工作量**、随输入规模单调增长，从而与 kvlang 同口径可比。

## results/ 快照（版本化，每次运行一个文件）

每次运行写一个独立快照 `results/results-<tag>-<UTC 时间戳>.csv`，文件名带
**当前 kvlang 版本**（`git describe --tags --abbrev=0`）与**运行时刻**，一目了然属于哪个版本何时跑的。
`--show` 汇总 `results/` 下全部快照。列：

| 列 | 含义 |
|----|------|
| `timestamp` | UTC ISO8601 |
| `version` | `git describe --tags --always --dirty`（含 commit/dirty，精确区分同 tag 内迭代） |
| `commit` | short HEAD |
| `cpu` | CPU 型号（取自 `/proc/cpuinfo`，跨机对比须同型号，硬件不同不可比） |
| `case` | case 名 |
| `input` | 算法输入 / 规模（如 `N=6`、`depth=6`、`base×5=325`），取自 kvlang 的 `__bench_input` |
| `samples` | 采样次数（取 min） |
| `kvlang_shm_ns` `kvlang_fs_ns` `kvlang_redis_ns` | kvlang 在三后端各自最优耗时（纳秒），缺失后端留空 |
| `python_ns` `rust_ns` `c_ns` | 原生/脚本基线最优耗时（纳秒），缺失实现留空 |
| `python_ver` `rust_ver` `c_ver` | 各基线的解释器/编译器版本（`3.12.7` / `1.97.1` / `13.3.0`），工具升级也会影响基线 |
| `valid` | 所有已跑列的功能输出是否逐字节一致 |

**跨版本对比**：`--show` 汇总所有快照，过滤同一 `cpu` + `case`，按 `version` 排序看某一 `kvlang_*_ns` 列趋势。
例如 #116 三维地址曾把 prime_sieve 从 33.37s 降到 27.32s——这类演进就沉淀在快照序列里。
三列并排还能看清「后端 I/O 代价」占 kvlang 单操作开销的比重随版本如何变化；`*_ver` 列则保证基线可追溯。

## 加新 case

1. 建 `cases/<name>/`，放 `<name>.{kv,py,rs,c}` 四份逻辑等价实现。
2. 规模写死在代码里（**勿随版本改动**，否则历史不可比），选让 kvlang 单次 ~2–3s（shm）的规模。
3. 每份实现末尾打印 `__bench_ns:`，kvlang 那份再打印 `__bench_input: <规模>`；功能输出保持四语言逐字节一致。
4. 缺某语言实现时该语言留空跳过，不影响其余（但 `valid` 需 ≥2 份可比）。
