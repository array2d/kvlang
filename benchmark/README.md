# KVLang 五路性能基准

十个程序各跑三档输入。每行记录同一规模下五种执行方式的最短耗时。默认各跑三次，逐次核对功能输出和两组 KVLang 的输入标签。任一执行失败、缺失计时或输出不一致，整轮退出且不写快照。

[Web 服务基准](web/)单独运行。用 `make benchmark-web` 比较 KVLang 解释执行、v9 自动融合、Lua 和 Go 的 HTTP 吞吐量和延迟。结果与下列五路算法数据分开记录。

## 运行

在仓库根目录执行。构建依赖 LLVM 和 KVSpace 源码，对照组需要 `gcc`、`rustc` 和 `python3`。

```sh
make kvlanglayout rwkernellayout runtimec3 v9 KVSPACE_SRC="$KVSPACE_SRC"
make benchmark
python3 benchmark/run.py -k quicksort --repeat 1 --no-write
python3 benchmark/run.py --check-fusion
python3 benchmark/run.py --show
```

`make benchmark` 和 `python3 benchmark/run.py` 共用入口。`-k` 按名称筛选，`--check-fusion` 只列出每个规模自动发布的读写码，`--show` 按时间从新到旧展示已有快照。

## 第 6 版的执行规则

用例用 `def` 定义函数，由布局器推导读写契约。运行器只替换 `__SCALE__`，再把同一份源码交给 kvlanglayout 两次。两组都用 rwkernellayout 在全新的共享内存 KVSpace 中登记同一批 C 读写码，随后从 `/lib/test` 运行。

- **纯解释**直接调用 `kvlang run`。普通函数由 runtimec3 解释，基础读写码照常执行。
- **自动融合**运行一次 `v9 compile "$store" /lib/ --rwfunc-only`。v9 自行选择整函数和可融合区域，调用所需的 C 实现仍来自 KVSpace。其余部分由 runtimec3 解释。没有发布任何产物时检查失败。
- **C、Rust、Python** 通过 `BENCH_SCALE` 接收相同规模。基线沿用 `gcc -O1`、`rustc -C opt-level=1` 和当前 Python 解释器。

每次由程序报告 `__bench_ns`。KVLang 在两次 `time/_now()` 之间计时，包含区间内的首次装载和调用。源码布局、v9 编译和结果打印在计时区间外。C 使用 `CLOCK_MONOTONIC`，Rust 使用 `Instant`，Python 使用 `perf_counter_ns`。短于时钟分辨率的操作可能报告零，原样记录，不能用零作分母。

## 冻结用例

按名称升序排列。保留 `cases/` 中四份实现和 `run.py` 中的 `SWEEP` 规模。新用例须提供四份实现、输入规模和一致的功能输出。KVLang 还需输出 `__bench_input` 标签。

| 用例 | 测量重点 | 算法 |
| --- | --- | --- |
| `binary_search` | 有序表折半 | int 键映射作数组，逐次二分求和 |
| `binary_trees` | 内存分配 + 指针/引用 | L/R 子结点映射建满树，遍历栈跟随指针计数 |
| `fib` | 调用 / 帧寻址深度 | naive 递归，key 长度随深度增长（对齐 #116） |
| `hash_table` | 哈希表增删查 | Knuth 乘法散列，插入 + 查找求和 |
| `iops` | 最小寻址单元往返地板价 | 单 key 读-改-写 `a=a+1`，per-op 延迟（对齐 #204，参考基线） |
| `k_nucleotide` | 字符串 + 哈希表 | 逐字符 `ord` 入哈希表统计碱基频次 |
| `matmul` | 浮点运算 + 循环优化 | 稠密方阵乘三重循环，float64 校验和 ×1e6 精确对齐；矩阵落**单个 compact XValue**（`[N,N]float64`，storetype=ARRAYND） |
| `nqueens` | 递归 + 整数位运算 + 分支 | 位掩码回溯，`occ ^ all` 求可用列、`0-avail` 取最低位 |
| `prime_sieve` | 计算 / 控制流密集 | 嵌套 `while` + 取模，O(n²) 内层迭代（参考基线） |
| `quicksort` | 数组访问 + 递归 | 显式栈迭代 Lomuto 分区，LCG 造数；待排数组与显式栈都落**单个 compact XValue**（`[N]int64`） |

## 快照

完整运行生成 `results/results-<version>-<UTC 时间戳>.csv`。文件名与行内版本一致，正式发布使用标签，未发布构建带提交标识。每个用例按规模升序排列。按同一处理器、用例、规模和 `harness_rev` 比较性能，结合 `version`、`commit` 和工具链版本识别运行环境。

| 字段 | 含义 |
| --- | --- |
| `c_ns`、`rust_ns`、`python_ns` | 三个基线的最短耗时，单位为纳秒 |
| `case`、`input` | 用例与输入标签 |
| `harness_rev` | 基准口径版本 |
| `kvlang_fused_ns` | v9 自动融合后运行完整程序的最短耗时，单位为纳秒 |
| `kvlang_interpreted_ns` | 纯解释运行完整程序的最短耗时，单位为纳秒 |
| `samples` | 每种执行方式的重复次数 |
| `v9_artifacts` | v9 发布的函数与区域总数，不能据此推断实际调用次数 |
| `valid` | 五路所有样本的功能输出校验结果 |

第 5 版的 `kvlang_shm_ns` 记录手工选择编译目标后的耗时。旧数据保留独立列，不能用于推算纯解释或自动融合的耗时。更早版本的标签和口径见[快照说明](results/README.md)。单独调用读写码的实验见 [v9 运行数据](../v9/docs/runtime-data.md)。
