# KVLang 教程

从[循环求和](runtimec/03-control/while.kv)看读参和写参，再看[就地修改调用者的坐标](runtimec/12-struct/09-ptr-param-mutate.kv)。想直接做题，可从 [LeetCode 202 快乐数](runtimec/08-leetcode/202_happy_number.kv) 开始。

## 跑通一个例子

在已构建的仓库根目录运行。前一次调用解释执行，后一次调用会使用 v9 能发布的编译产物。两次都应输出 `1`。

```bash
(
  set -e
  directory=$(mktemp -d)
  trap 'rm -rf "$directory"' EXIT
  store="shm://$directory/library"
  bin/kvlanglayout rwkernel "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
  bin/kvlanglayout tutorial/runtimec/08-leetcode/202_happy_number.kv "$store"
  bin/kvlang run "$store" /lib/test
  bin/v9 compile "$store" /lib/ --rwfunc-only
  bin/kvlang run "$store" /lib/test
)
```

## 按主题找例子

同一主题下的文件来自不同年代。目录名里的 `runtimec`、`byteseek` 和 `byteseek-stdlib` 标记来源。当前执行入口是 `bin/kvlang run`。表中按学习顺序分组，组内按原编号升序排列。文件数包含反例和多文件程序的各个部分。

| 学习主题 | 目录 | 文件数 | 重点 |
|---|---|---:|---|
| 程序基础 | [01 基础](runtimec/01-basics/) | 19 | 变量、数值、布尔值与输出 |
| 程序基础 | [02 函数](runtimec/02-func/) | 7 | 读写参、嵌套调用、递归 |
| 程序基础 | [03 控制流](runtimec/03-control/) | 6 | 分支、循环和退出条件 |
| 程序基础 | [07 库](runtimec/07-lib/) · [遍历库](byteseek-stdlib/07-lib/) | 13 | 命名空间、跨文件调用 |
| 数据与寻址 | [04 数组](runtimec/04-ndarray/) | 18 | 连续数组、稀疏键与坐标 |
| 数据与寻址 | [05 字典](runtimec/05-dict/) | 5 | 静态成员和动态键 |
| 数据与寻址 | [10 类型](runtimec/10-types/) | 8 | 类型约束、指针、参数绑定 |
| 数据与寻址 | [11 字符串](runtimec/11-string/) | 10 | 编码、字符、拼接和格式化 |
| 数据与寻址 | [12 结构体](runtimec/12-struct/) | 11 | 组、字段、链表与树 |
| 算法 | [06 经典算法](runtimec/06-algo/) | 8 | 最大公约数、递归、统计 |
| LeetCode | [08 题解](runtimec/08-leetcode/) | 88 | 84 个题号，含 4 道题的第二种解法 |
| 标准库与宿主 | [13 时间与字符串](byteseek-stdlib/13-stdlib/) · [键与数学](runtimec/13-stdlib/) · [函数与反射](byteseek/13-stdlib/) | 33 | 需要先登记对应的库 |
| 标准库与宿主 | [14 外部交互](byteseek/14-networld/) | 14 | 进程、文件与目录 |
| 调试与执行 | [09 调试](runtimec/09-debugger/) | 4 | 暂停、调用栈 |
| 调试与执行 | [15 虚拟线程](runtimec/15-vthread/) · [恢复与查看栈](byteseek/15-vthread/) · [等待](byteseek-stdlib/15-vthread/) | 6 | 创建、执行与恢复 |
| 回归验证 | [16 历史语料](runtimec/16-runtimec-corpus/) | 48 | 语义边界、预期错误和已知限制 |

## 如何判断布局失败

每个文件使用独立的 KVSpace。先单独布局，再登记读写码检查真实签名，最后按依赖顺序登记库。布局成功只说明通过本次静态检查。调用一个未登记的读写码时，仍可能在执行阶段报错。

以 [86002b4b](https://github.com/array2d/kvlang/commit/86002b4bb0c9240dc2f0468f97890238766db479) 和 KVSpace v0.3.46 为基线，按登记顺序比较 298 份文件。

| 输入环境 | 布局通过 | 布局拒绝 | 相对上一行的变化 |
|---|---:|---:|---|
| 单文件，空库 | 162 | 136 | 初始统计 |
| 登记 85 个 C 读写码 | 149 | 149 | 4 份补齐签名后通过，另有 17 份暴露类型或参数数量不符 |
| 再登记 6 个可用标准库文件 | 156 | 142 | 5 份时长、2 份进程封装示例通过 |

这 6 份标准库文件依次为 [http](../stdlib/http.kv)、[kvlangbrief](../stdlib/kvlang/kvlangbrief.kv)、[python](../stdlib/networld/python.kv)、[shell](../stdlib/networld/shell.kv)、[duration](../stdlib/time/duration.kv)、[time](../stdlib/time.kv)。使用哪个库，就在布局示例前登记它及其依赖。运行涉及进程和文件操作的示例前，请先看清要执行的命令及目标路径。

### 136 份空库失败的原因

每份文件按首要原因只计一次，按文件数降序排列。点击原因可查看对应样例。LeetCode 组的 26 份分别涉及链表和树的指针（11）、读写约束（6）、全局路径（6）和 map 键类型（3）。

| 首要原因 | 文件数 | 处理方法 |
|---|---:|---|
| [普通写参回读或同一键同时传入读写两侧](runtimec/02-func/accumulator.kv) | 26 | 读写原键时，只在定义的写侧声明一次 `inplace` |
| [函数体写死全局数据路径](runtimec/05-dict/abs_dynamic_key.kv) | 23 | 顶层初始化代码绑定外部键，函数通过参数访问。临时数据使用局部键 |
| [依赖的标准库自身不能完成布局](byteseek/13-stdlib/math/functions.kv) | 21 | 检查被调函数及签名，例如 `math/fclamp` 的浮点实参 |
| [链表、树和图中的指针来源](runtimec/12-struct/03-linked-list.kv) | 17 | 区分组、指向组的值和形参绑定，验证逐层操作的原键 |
| [旧数组接口](runtimec/04-ndarray/array_slice.kv) | 15 | 先核对切片、形状、重解释和稀疏数组的语义 |
| [map 键类型、下标或解引用](runtimec/04-ndarray/map_coord.kv) | 9 | 区分连续数组的 `a[i]`、整数键 `m/0` 和动态键 `m/{i}` |
| [只缺已有标准库](byteseek-stdlib/13-stdlib/duration/abs_clamp.kv) | 7 | 先登记时长、Shell 或 Python 封装 |
| [旧扩展存储、声明或隐式类型转换](runtimec/01-basics/type_narrowing.kv) | 5 | 单独保留待实现的引用形式，检查值的确切类型 |
| [只缺读写码签名](byteseek/14-networld/01-exec.kv) | 4 | 先登记 `networld/proc/_exec`，再校验可选参数的 `_` |
| [故意触发类型诊断](runtimec/16-runtimec-corpus/types/empty_kindexpr.kv) | 3 | 核对文件头指定的诊断，保留拒绝行为 |
| [多维坐标的旧类型表达式](runtimec/04-ndarray/geo_coord.kv) | 3 | KVSpace 能编码同类型坐标，KVLang 的 map 键类型仍有独立约束 |
| [跨文件依赖和重复定义](runtimec/07-lib/multi/lib_b.kv) | 2 | [cross](runtimec/07-lib/cross/) 和 [multi](runtimec/07-lib/multi/) 分别先加载同目录的 `lib_a.kv`，再检查 `lib_b.kv` |
| [只有说明](runtimec/16-runtimec-corpus/known-limitations/body_capacity_over_limit.kv) | 1 | 等待运行时错误断言，不计为可执行正例 |

复现空库统计时，以下命令的 `layout_failed` 是拒绝的文件数，包含预期报错。

```bash
cargo test --locked --manifest-path layout/Cargo.toml --test crash_resume_corpus -- --ignored --nocapture crash_resume_corpus verbose
```
