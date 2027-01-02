# kvlanglayout

`kvlanglayout(source) → (rw /lib/, initializers)`

每个键只在签名的一侧出现。kvlanglayout 按源码原地更新 KVSpace 的 `/lib`，返回本次产生的初始化函数名。

## 用户的话（本目录的第一原则）

> 我不太熟悉 rust 语法和标准库，我的理念是只要给我正确的把 kvlang 源码布局到 kvspace 就 ok，
> 但我还是希望 layout 的实现，优雅一些。

这句话决定了两件事：

1. **正确性优先于一切**：读的人不打算读 Rust 代码，只打算看「布局到 kvspace 的结果对不对」。
   所以**产物是唯一的验收面**——`kvspace tree /lib/<f>` 打出来的东西不对，代码再漂亮也是错的。
2. **但优雅是要求，不是愿望**：因为读的人不看代码，代码的整洁不会靠 review 逼出来，
   所以它必须在每一次改动时被主动维护。

## 优雅在这里的具体含义

不是「用了 fancy 的 Rust 特性」——恰恰相反：

- **一条规则只有一处定义**。同一件事两个实现必然漂移，本轮已实测到多次
  （`lit_to_type` 与另外三处对字符串字面量给出不同答案）。
- **判据写在该判据的层**。不拿「文本长得像 X」代替「语义是 X」；不用显示层
  （CLI 的 `None`、`bin/` 里的旧产物）回答事实层的问题。
- **失败要有名字**。`unwrap_or_default()` 把失败折成空串，下游再也看不出这里错过。
  空类型本身是合法的「缺席」——用它当哨兵就是「哨兵越出数据域」。
- **不写注释解释烂代码**，而是把烂代码改成不需要解释。

## kvlanglayout 与 v9 的边界

`def foo() -> () { … }` 定义有 KVLang 函数体的普通函数。末段以 `_` 开头的名称专属读写码。
kvlanglayout 按名称末段区分调用类别，无需运行时清单。普通函数可在写参后指定目标，如 `def square(*[4]float64 #x) -> (*[4]float64 #y) on gpu/nvidia { … }`。调用时省略 `on`，如 `y:[4]float64 = square(x)`。

- `foo()` 写入 `rwfunc` 槽，目标为 `/lib/foo`。
- `math/_foo()` 写入 `rwkernel` 槽，目标为 `math/_foo`。绑定写参或用作值时，须先在 KVSpace 登记签名。无写参的独立调用可先布局。是否有实现由执行方判定。
- 算术、赋值和控制流也使用同一套名称，如 `_add`、`_copy`、`_branch` 和 `_return`。前缀规则只作用于指令名。

`rwfunc` 的函数目录以 `/lib/a/foo/` 为例。`.text/[0,0]` 存读参数量、写参数量和变参标记。
从 `.text/[1,0]` 起，每行的第 0 列存指令，负列存读槽，正列存写槽。
普通函数和读写码都用 `.param/[0,-1]` 与 `.param/[0,1]` 定义首个读参与写参。
调用时栈帧中的 `[0,±i]` 绑定调用方原键。读写形参都可用 `#` 声明别名。普通函数省略修饰时，布局器沿可达控制流推导读写效果。手写读写码由实现者声明，左侧默认 `r`，右侧默认 `W`。
读侧可写 `r`、`R`，写侧可写 `w`、`W`、`rw`、`rW`、`Rw`、`RW`。小写表示许可，大写还要求每条正常返回路径都完成该操作。先写后读算读，传递原键和 `isnullptr` 不算读。`optional` 位于标记之前，只影响绑定。

最后一个读参可声明为变参，如 `def println(*[]bit... #values) -> ()`。它接受零个或多个单值，调用方每个原键仍各占一个负列。函数体用 `stdio/println(*values...)` 将整组转发到另一个变参的末尾。布局器逐项检查实参类型和读权限。变参不能加 `optional`，也不能单独解引用。

分支合并时，许可取并集，保证取交集。循环计入零次执行的路径。子调用按参数位映射到原键，递归调用从可证明的正常返回开始求不动点。显式标记若禁止可能的访问，或要求无法证明的访问，布局失败。修改读写契约后须重新布局调用方。

无写参直接调用 `println(x)`。全部写参只写时用 `y = f(x)`。任一写参可读时用 `f(x) -> (y, z)`，按顺序列出所有写参，未绑定的可选位保留 `_`。两种写法都直接绑定原键。

局部标量的初始化还要证明每条正常返回路径都写入，且首次写入前不读旧值。先写后读的 `RW` 仍用 `->`，但可以初始化新标量。布局器把该证明写入 `.param/`，跨文件布局、v9 和 runtimec3 共享这一判断。手写读写码仅声明 `RW` 不能证明先后顺序。

固定路径直接写进签名，如 `int64 /counter` 或 `/lib/`。固定路径必须绑定，不能用 `optional` 或变参。函数体只能使用签名中已声明的绝对路径，`/lib/` 不授权直接使用 `/lib/other`。
普通函数的 `.src` 保留定义对应的原始源码字节。v9 从 KVSpace 读取源码和签名，判定 CPU 融合范围。
默认目标 `cpu` 可解释执行，格式化时省略 `on cpu`。非默认目标写入普通函数的 `.target`，类型为 `[]char/utf8`。编译器按完整路径段匹配目标范围。发布后，读写码的 `.isa` 记录具体架构。缺少匹配的有效产物时，非默认目标的调用直接报错。

## 标准库的语言入口

实现按完整库名分别从 1 编号。顶层的 [`1`](../stdlib/math.kv)、[`animation/1`](../stdlib/animation/timing.kv) 和 [`skeleton/1`](../stdlib/skeleton/skeleton.kv) 对应不同函数。同一个库可以跨文件，新增函数沿用这个库的下一编号。移动文件和修改译名都保留已有编号。

每种语言一个目录。顶层函数在同名文件里，例如 [中文/中文.kv](../stdlib/中文/中文.kv)。有库名时，文件的相对路径与本地化的库名一致，例如 [中文/网络/超文本传输.kv](../stdlib/中文/网络/超文本传输.kv)。每个入口都是普通 KVLang 函数。

```kv
def 限定范围(*int64 #值, *int64 #最小值, *int64 #最大值) -> (*int64 #结果) {
    *结果 = 1(*值, *最小值, *最大值)
}
```

在仓库根目录运行下面的命令，输出为 `18 26`。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/stdio/print.kv "$store"
bin/kvlanglayout stdlib/print.kv "$store" --language=中文
bin/kvlanglayout stdlib/math.kv "$store" --language=中文,English
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def test() -> () {
    打印行(限定范围(16, 18, 26), clamp(33, 18, 26))
}
KV
bin/kvlang run "$store" /lib/test
```

省略 `--language` 时使用 `English`。多个目录名用逗号连接。当前可选 `Deutsch`、`English`、`español`、`français`、`português`、`русский`、`العربية`、`हिन्दी`、`中文`、`日本語`。

- 加载实现文件时，只登记文件内编号对应的入口。例如 [计时](../stdlib/animation/timing.kv) 提供 `animation/1` 到 `animation/4`，[轨迹](../stdlib/animation/trajectory.kv) 提供 `animation/5` 到 `animation/7`。
- 直接加载语言文件可以给已登记的实现补充入口。例如运行上例后，`bin/kvlanglayout stdlib/français/français.kv "$store"` 可以补入 `borner`。同名入口必须指向同一编号。布局时校验原键顺序、类型、可选性、变参、读写效果和目标架构。
- `v9` 可以把符合融合条件的转发调用内联。外部库自行命名，无需编号或提供多种语言。

## 在 KVLang 中调用 kvlanglayout

登记 [`kvlang/_layout`](../rwkernel/kvlang/_layout.c) 后，普通函数可以把一个源码键交给同一个 kvlanglayout。

```kv
def install(*[]char/utf32 #source) -> (/lib/, *[]char/utf32 #result) {
    kvlang/_layout(*source) -> (/lib/, *result)
}
```

读写码的完整签名为 `def kvlang/_layout(R []char/utf32 #source) -> (rw /lib/, W []char/utf32 #result)`。`[0,1]` 绑定库索引，`[0,2]` 绑定结果键。每层调用都显式传入 `/lib/`。`kvlang run` 和 `kvlang call` 都从入口签名绑定固定路径。用 `kvlang call` 绑定其余键时，依次提供 `--read` 和 `--write`。

宿主把定义写入调用者所在的 KVSpace。只有定义时结果为空字符串。有顶层语句时结果按行列出初始化函数名，由调用者另行启动。失败时结果以 `error: ` 开头。新函数登记后再布局引用它的调用者。

在仓库根目录运行下面的例子。第一次执行登记 `square`，第二次执行使用新函数，输出 `9.0`。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/kvlang/_layout.c rwkernel/string/_len.c rwkernel/stdio/_write.c rwkernel/stdio/_writeerror.c rwkernel/_copy.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def prepare() -> (/lib/) {
    kvlang/_layout("def square(*float64 #x) -> (*float64 #result) { *result = *x × *x }") -> (/lib/, status:[]char/utf32)
    if (string/_len(status) > 0) { println(status) }
}
KV
bin/kvlang run "$store" /lib/prepare
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def calculate() -> () {
    value:float64 = square(3.0)
    println(value)
}
KV
bin/kvlang run "$store" /lib/calculate
```

## 在 KVLang 中读取函数

[`kvlang/_function`](../rwkernel/kvlang/_function.c) 接收完整调用名。它通过 `kvlangLayoutVisitFunction` 检查原始 `.src`、签名和指令表是否一致。检查成功后，写参得到一份可独立读取的 `map`。读取过程不运行目标函数。

接着上例运行下面的代码。输出 `_mul` 和 `float64`，分别来自第一行指令和第一个读形参。

```bash
bin/rwkernellayout "$store" clang rwkernel/kvlang/{_function,_resolvekey}.c rwkernel/ndarray/_fill.c
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def inspect() -> () {
    function/:map = kvlang/_function("square")
    error:[]char/utf32 = function/error
    if (string/_len(error) > 0) {
        println(error)
        return
    }
    instruction:[2]int64 = ndarray/_fill(1,0)
    parameter:[2]int64 = ndarray/_fill(0,-1)
    operation:[]char/utf32 = function/names/{instruction}
    element:[]char/utf32 = function/types/{parameter}
    println(operation,element)
}
KV
bin/kvlang run "$store" /lib/inspect
```

先读 `error`，空串表示成功。按坐标读取各字段时，第 0 行是签名，第 1 行起是指令，负列读、正列写，第 0 列是调用。返回表用 `[2]int64` 作为坐标键，便于用 `ndarray/_fill` 构造。原始指令表的键仍是 `[2]int32`。

| 字段（按名称升序） | 键 | 内容 |
| --- | --- | --- |
| `columns/`、`lines/` | 行号 | 在函数源码中的列号、行号，从 1 开始 |
| `flags/` | 坐标 | 形参标记或指令标记。形参从第 0 位到第 7 位依次为可选、写侧允许读、指针、必读、变参、路径范围（两位）、写侧允许不写 |
| `integers/` | 坐标 | 可直接用于索引和跳转的 int64 常量 |
| `literals/` | 坐标 | 除 int64 外可直接写回源码的标量常量文本 |
| `names/` | 坐标 | 形参别名、调用名或操作数名。常量的名称为空 |
| `reads/`、`writes/` | 行号 | 读、写槽数量，含第 0 行 |
| `rows` | 单键 | 指令行数 |
| `types/` | 坐标 | 目标类型，指令第 0 列为 `rwfunc` 或 `rwkernel` |
| `values/` | 坐标 | 常量的原始类型和二进制值 |

每次读取都会替换整个结果组，失败时先看 `error`。在 KVLang 中可以通过 `integers/{position}` 读取整数，通过 `literals/{position}` 读取其他标量的源码写法。`values/` 保留异构常量，当前可由 KVSpace 接口读取。KVLang 的动态下标只支持值类型已确定的 map。

## 独立登记读写码

`kvlanglayout` 只接收 KVLang 代码。`.kv` 中出现读写码定义时，整个文件在写入前被拒绝。
[`rwkernellayout`](../rwkernellayout/) 批量读取独立源文件，以首行 `// def` 作为签名，复用本模块的参数文法。
给定签名后，普通函数的类型检查和布局不需要本地实现文件或外语编译器。

```sh
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/stdio/_write.c rwkernel/stdio/_writeerror.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/rwkernellayout "$store" nvcc tutorial/cuda/_add.cu
bin/kvlanglayout tutorial/cuda/01-add.kv "$store"
```

第一条登记命令接收 `.c`，编译器可选 `clang` 或 `gcc`。`rustc` 对应 `.rs`，`nvcc` 对应 `.cu`。登记只写入 KVSpace，编译和发布由 v9 或 rwkernelcuda 完成。

### 读写码的架构范围

读写码默认使用 `cpu`，例如 `def math/_neg(int64 #value) -> (int64 #result)`。
其他架构在写参后指定，例如 `on cpu/arm/aarch64` 或 `on gpu/nvidia`。
C 和 Rust 可登记在 `cpu` 及其子路径下，
CUDA 可登记在 `gpu`、`gpu/nvidia` 及后者的子路径下。
架构路径的每段以小写英文字母开头，后续可用小写英文字母、数字和下划线，保留 `c`、`cuda`、`rust` 作为语言目录名。

同一调用名共用一份 `.param/`。各实现的方向、位置、类型、变参和权限必须一致，形参别名可省略。
同一批次内，每个调用名在一个架构范围内只能登记一次。同一架构范围不能混用不同语言。
以 `/lib/math/_neg/` 下的 C 实现为例。

- `.src/cpu/c/neg.c` 保存主文件。引用的本地头文件按相对路径存入同一源码目录。
- `.implementation/` 和架构路径的每一级都是 KVSpace 索引，执行器沿锚点逐段查找。
- `.implementation/cpu/c/` 下的 `compiler` 标明编译器，`target` 标明 `host`、`slot` 或 `compute` 调度类别。
- `‥ctime` 在实现登记完成时写入。同一来源原样重放保持时间不变，更新只影响对应的实现目录。

具体目标按完整路径段从长到短选择唯一实现，再检查编译器能否处理其语言。
例如 `gpu/nvidia/sm_90` 优先匹配同名目标，其次是 `gpu/nvidia` 和 `gpu`。
仅登记源码不写 `.isa`。发布方用它记录已选的具体架构。更新已选实现或新增匹配度更高的实现会清除该选择。

runtimec3 构建时通过 `rwkernellayout --select-c` 一次检查内置目录和 `KVLANG_RWKERNEL_DIRECTORIES` 下的声明。
每个目录中的相对路径必须与调用名一致，如 `math/_neg.c`。构建只编入目标 CPU 匹配最具体的实现，缺少匹配或同级重名时终止。

## 为什么读的人不看 Rust 也不影响正确性

因为**布局产物是可验证的**：

```bash
store="shm://$(mktemp -d)/library"
./bin/kvlanglayout my.kv "$store"
./bin/kvlanglayout printlib my.kv /lib/a/foo "$store"
```

`printlib` 会把产物重建成可读的 kvlang 源码并逐槽标注类型——**产物对不对，
不需要读 Rust 就能判断。**

## 目录

| 文件 | 职责 |
|---|---|
| `src/ast.rs` | 抽象语法树及指令的操作码和读参 |
| `src/capi.rs` / `src/ffi.rs` | 对外 C 接口及 KVSpace 访问 |
| `src/code.rs` | 检查调用和写槽，向 KVSpace 写入布局结果 |
| `src/kvkind.rs` / `src/langtype.rs` | 类型的存储形式与文法 |
| `src/lower.rs` | 类型推导、特化判定和指令展开 |
| `src/parser.rs` | 递归下降语法分析和 Pratt 表达式解析 |
| `src/scanner.rs` | 逐字符扫描源码并生成词法单元 |
| `src/symbol.rs` | 算子名称、语义和优先级 |

## 改这个目录时

- 运行 `cargo test` 和 `tutorial/` 回归，核对 KVSpace 中的声明、源码和指令表。
- 测量前确认 `bin/kvlanglayout` 和布局动态库来自同一次构建。
