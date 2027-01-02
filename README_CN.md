<div align="center">

<img src="docs/kvlang-mark.svg" width="104" alt="kvlang logo">

# kvlang

**让人类、智能体、CPU 和 GPU 共用一门编程语言**

[![CI](https://github.com/array2d/kvlang/actions/workflows/ci.yml/badge.svg)](https://github.com/array2d/kvlang/actions/workflows/ci.yml) [![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE) [![Tutorial Examples](https://img.shields.io/badge/tutorials-271%20CPU%20files-4c1)](tutorial/) [![Spec](https://img.shields.io/badge/spec-88%20chapters-blueviolet)](stdlib/kvlang/spec/)

[English](README.md) · **简体中文**

</div>

## 用 `on` 指定执行架构

普通函数默认在 CPU 上执行。把 `on gpu/nvidia` 写在输出列表后，就指定了 `square` 必须在 NVIDIA GPU 上执行。调用者仍然写 `square(x)`。

```kv
def square(*[4]float64 #x) -> (*[4]float64 #y) on gpu/nvidia {
    index:int64 = 0
    while (index < 4) {
        (*y)[index] = (*x)[index] × (*x)[index]
        index = index + 1
    }
}

def show() -> () {
    x:[4]float64 = cuda/_fill4(1.0, 2.0, 3.0, 4.0)
    y:[4]float64 = square(x)
    result:[4]float64 = cuda/_d2h(y)
    println(result[3])
}
```

`show` 在 CPU 上运行。它先让 GPU 在显存中创建四个数，再调用 `square` 计算各自的平方。最后用 `cuda/_d2h` 显式把结果传回主存，打印 `16.0`。

[用 TVM 运行这个例子](workspace/676/tvm/README.md#on)。若要限定到 RTX 2060 对应的架构，可以写 `on gpu/nvidia/sm_75`。指定非默认架构后，产物缺失、过期或与设备不匹配，调用都会报错。格式化时会省略显式的 `on cpu`。

## 从需求到机器指令

需求可以由人提出，也可以来自外部环境。人把需求直接写成顶层函数的定义，约束输入和输出。智能体根据这份约定实现函数体，调用各领域的基础库。面向不同指令集架构的编译器再把计算转换为机器指令。

### 上层 · 人定义输入输出，智能体实现函数

仓库管理员想知道一批订单处理完还剩多少库存。仓储系统收到新订单时，也会触发同样的计算。

**人定义顶层函数。** 用熟悉的文字给函数和参数命名，签名写作 `def 处理订单(*int64 #初始库存, *[]int64 #订单) -> (*int64 #剩余库存)`。

- **输入**是非负的初始库存，以及按到达顺序排列的订单数量。每笔订单的数量必须为正。
- **输出**是剩余库存。按顺序逐单处理，够发就扣减，不够就跳过并继续处理下一单。两个输入键都保持原值。

**智能体实现函数体。** 下面的实现检查输入，逐单调用 `发货`，最后写出剩余库存。验收函数给出一组具体数据，初始库存为 5，订单为 `[3, 4]`，预期剩余 2。人和智能体都可以用中文、英文、法语或俄语命名，遵循同一套 kvlang 语法。

```kv
def 处理订单(*int64 #初始库存, *[]int64 #订单) -> (*int64 #剩余库存) {
    _assert(*初始库存 >= 0)
    库存:int64 = *初始库存
    for (数量 in *订单) {
        _assert(数量 > 0)
        发货(数量) -> (库存)
    }
    *剩余库存 = 库存
}

def 发货(*int64 #数量) -> (*int64 #库存) {
    if (*数量 <= *库存) {
        *库存 = *库存 - *数量
    }
}

def 验收订单() -> () {
    订单:[]int64 = [3, 4]
    剩余:int64 = 处理订单(5, 订单)
    _assert(剩余 == 2)
    打印行(剩余)
}
```

<details>
<summary>English · process_orders(…)</summary>

```kv
def process_orders(*int64 #initial_stock, *[]int64 #orders) -> (*int64 #remaining_stock) {
    _assert(*initial_stock >= 0)
    stock:int64 = *initial_stock
    for (quantity in *orders) {
        _assert(quantity > 0)
        ship(quantity) -> (stock)
    }
    *remaining_stock = stock
}

def ship(*int64 #quantity) -> (*int64 #stock) {
    if (*quantity <= *stock) {
        *stock = *stock - *quantity
    }
}

def check_orders() -> () {
    orders:[]int64 = [3, 4]
    remaining:int64 = process_orders(5, orders)
    _assert(remaining == 2)
    println(remaining)
}
```

</details>

<details>
<summary>Français · traiter_les_commandes(…)</summary>

```kv
def traiter_les_commandes(*int64 #stock_initial, *[]int64 #commandes) -> (*int64 #stock_restant) {
    _assert(*stock_initial >= 0)
    stock:int64 = *stock_initial
    for (quantité in *commandes) {
        _assert(quantité > 0)
        expédier(quantité) -> (stock)
    }
    *stock_restant = stock
}

def expédier(*int64 #quantité) -> (*int64 #stock) {
    if (*quantité <= *stock) {
        *stock = *stock - *quantité
    }
}

def vérifier_les_commandes() -> () {
    commandes:[]int64 = [3, 4]
    reste:int64 = traiter_les_commandes(5, commandes)
    _assert(reste == 2)
    afficher_ligne(reste)
}
```

</details>

<details>
<summary>Русский · обработать_заказы(…)</summary>

```kv
def обработать_заказы(*int64 #начальный_запас, *[]int64 #заказы) -> (*int64 #остаток) {
    _assert(*начальный_запас >= 0)
    запас:int64 = *начальный_запас
    for (количество in *заказы) {
        _assert(количество > 0)
        отгрузить(количество) -> (запас)
    }
    *остаток = запас
}

def отгрузить(*int64 #количество) -> (*int64 #запас) {
    if (*количество <= *запас) {
        *запас = *запас - *количество
    }
}

def проверить_заказы() -> () {
    заказы:[]int64 = [3, 4]
    результат:int64 = обработать_заказы(5, заказы)
    _assert(результат == 2)
    печатать_строку(результат)
}
```

</details>

先登记读写码，再按顺序加载输出库。第二条命令为这四个例子同时加载四种语言。

```bash
bin/kvlanglayout stdlib/stdio/print.kv "$store"
bin/kvlanglayout stdlib/print.kv "$store" --language=English,中文,français,русский
```

将上面四个程序加载到同一个 KVSpace。运行 `bin/kvlang run "$store" /lib/验收订单`。其他三个入口是 `/lib/check_orders`、`/lib/vérifier_les_commandes` 和 `/lib/проверить_заказы`。四个入口都应输出 `2`。

### 中层 · kvlang 为不同领域提供基础库

上层函数可以调用 [`字符串/包含`](stdlib/中文/字符串.kv)、[`网络/超文本传输/获取`](stdlib/中文/网络/超文本传输.kv) 和 [`多维数组/求和`](stdlib/中文/多维数组.kv)。[DeepX](https://github.com/array2d/deepx/tree/main/lib) 在这一层提供模型训练和推理所需的函数与读写码。

每种语言有独立的目录，包名、函数名和参数名都可以使用母语。[`打印行`](stdlib/中文/中文.kv) 和 [`println`](stdlib/English/English.kv) 把调用者的原键交给同一个顶层函数 [`14`](stdlib/print.kv)。[`stdio/2`](stdlib/stdio/print.kv) 选择分隔符和换行符，再调用读写码 [`stdio/_write`](rwkernel/stdio/_write.c)。

```kv
def 打印行(*[]bit... #各值) -> () {
    14(*各值...)
}
```

每个完整库名独立从 1 编号。顶层 `1`、`skeleton/1`、`graphics/1` 对应三个独立的函数。已有编号保持不变。省略 `--language` 时加载英语。只为本次加载的实现登记语言入口。外部库可以自由命名。

[`动画/位置`](stdlib/中文/动画.kv) 和 [`animation/position`](stdlib/English/animation.kv) 共用 [`animation/7`](stdlib/animation/trajectory.kv)。同一库里的 [计时函数](stdlib/animation/timing.kv) 可以单独加载。十种语言的选择方法见 [kvlanglayout](kvlanglayout/README.md#标准库的语言入口)。

### 下层 · 编译器按目标指令集架构（ISA）生成机器指令

同一个函数可以有多份编译产物。编译器针对各自的目标架构生成指令，`runtimec3` 选择与设备匹配的产物执行。

- **CPU 已实现。** [v9](v9/) 通过 LLVM 将可融合的计算编译成 AArch64 或 x86-64 机器码。上例中的 `发货` 可以编译成读写码 `_发货`，由 `处理订单` 调用。
- **GPU 编译处于实验阶段。** 除了[手写 CUDA 读写码](tutorial/cuda/)，[#708 的原型](https://github.com/array2d/kvlang/issues/708) 已能用 Apache TVM 和 `nvcc` 编译部分逐元素循环。`rwkernelcuda` 把 `cubin` 发布到 KVSpace，由运行时在 GPU 上发射。直接生成 PTX 仍在探索中。
- **3D 渲染。** 在 [KVLang 中用 `on gpu` 编写顶点和片元函数](tutorial/3d/trefoil/shader.kv)，由 [`rwkernelglsl`](tool/glsl/) 编译成 OpenGL 着色语言（GLSL）。也可[直接调用手写 GLSL](tutorial/3d/trefoil/render.kv)，分别传入[顶点](tutorial/3d/trefoil/knot.vert)和[片元](tutorial/3d/trefoil/knot.frag)文件。Apple M4 与 NVIDIA RTX 2060 上，两条路径在各自设备的颜色和深度逐字节相同。

> [!IMPORTANT]
> **规范是唯一事实源。** 语言事实在 [`stdlib/kvlang/spec/`](stdlib/kvlang/spec/)——84 章规范性条文加唯一权威文法，以 kvlang 自身书写、kvlanglayout 落进 `/lib/kvlang/spec/…`。语言行为的任何改动一律规范驱动：先改规范条款及其锚定示例，再改实现，直至锚定 tutorial 在所有后端通过。规范与实现不符时以规范为准，实现视为缺陷。本 README 为教学衍生。

## 目录

- [执行架构](#执行架构)
- [从 score 到 _score](#从-score-到-_score)
- [应用场景](#应用场景)

- [目录结构](#目录结构)
- [开始使用](#开始使用) — [安装](#安装) · [Quick Start](#quick-start从源码)
- [Language Guide](#language-guide) — [十条铁律](#十条铁律先读这条) · [程序结构](#程序结构) · [写入两形态](#写入两形态-与--) · [类型](#类型) · [langtype](#langtype两型) · [数组](#ndarray) · [map 与 struct](#map成员访问与-struct) · [指针](#指针) · [控制流](#控制流仅限-rwfunc-体内) · [操作符](#操作符) · [内建函数](#内建函数) · [完整示例](#完整示例)
- [Tutorial](#tutorial)
- [Benchmark](#benchmark)
- [规范](#规范)
- [License](#license)

## 执行架构

kvlang 用一棵 KVSpace 树统一寻址代码和数据。`runtimec3` 可以解释 `rwfunc`，也可以通过 `launchrwkernel` 发射已发布的 `rwkernel`。同一个读写码可以有多份产物，`.isa` 指定本次使用的目标架构。

[提案 #676](https://github.com/array2d/kvlang/issues/676) 把函数的读写语义、一次读写码调用的执行范围和目标处理器的机器指令分开。多个函数可以融合成一个读写码，一个函数也可以拆成多个读写码。调用方只需知道读写接口。

![runtimec3 在 KVSpace 中解释普通函数。v9 融合 CPU 代码，nvcc 单独编译 CUDA 代码，runtimec3 按架构发射读写码。](docs/kvlang-architecture.zh.png)

1. **rwfunc · 定义**　[`kvlanglayout`](kvlanglayout/) 把源码、参数和指令放入 `/lib/`。[解释器](runtimec3/src/rwfunc.c) 逐条读取指令，将实参绑定到调用方的原键。
2. **rwkernel · 编译**　[`v9`](v9/) 为 CPU 融合符合条件的 KVLang 函数和 C 实现。[`rwkernelcuda`](tool/publish.c) 从 KVSpace 读取 CUDA 实现和参数，交给 `nvcc` 编译，在目标 GPU 验证后发布。同一个调用名下可以同时保存 `/lib/arithmetic/_add/cpu/x86_64` 和 `/lib/arithmetic/_add/gpu/sm_75`。
3. **ISA · 发射**　[`launchrwkernel`](runtimec3/rwkernellaunch/launch.c) 核对 `.isa` 选择的完整架构、产物属性和实际设备。[CPU 发射器](runtimec3/rwkernellaunch/cpu/native.c) 在 AArch64 和 x86-64 上复用可执行页。可选的 [CUDA 发射器](runtimec3/rwkernellaunch/gpu/cuda.c) 从 KVSpace 装载设备二进制，通过 `cudaLaunchKernel` 执行。

[`rwkernellayout`](rwkernellayout/) 从独立源码首行读取签名并登记实现。`.kv` 中可以调用读写码，禁止定义读写码或内嵌外语实现。手写读写码默认在 `cpu` 执行，其他架构用 `on` 指定。[同名实现示例](tutorial/cuda/test.py)使用 `def arithmetic/_add(int64 #left, int64 #right) -> (int64 #result)`，另一份实现在末尾加上 `on gpu/nvidia`。两者共用签名，调用处只写 `result = arithmetic/_add(left, right)`。编译时按完整路径段选取最长匹配，详见[登记与选择规则](kvlanglayout/README.md)。

CUDA 读写码支持标量和 `ndarray` 键。张量形状保存在 `langtype` 中，跨设备复制由 KVLang 显式调用。[点积](tutorial/cuda/03-dot-product.kv)在显存初始化两个向量，最后用 `cuda/_d2h` 回传结果。[激活](tutorial/cuda/04-activation.kv)用 `cuda/_h2d` 上传 CPU 矩阵，在显存原位更新，再回传到独立的 CPU 键。[GPU 测试](runtimec3/rwkernellaunch/tests/cuda.cu)覆盖两种传输方向和原位写入。默认构建无需安装 CUDA。

## 从 score 到 _score

`score(3, 4, 5)` 先调用 `affine` 得到 17，再计算平方得到 **289**。

```kv
def affine(*int64 #value, *int64 #scale, *int64 #bias) -> (*int64 #result) {
    *result = _add(_mul(*value, *scale), *bias)
}

def score(*int64 #value, *int64 #scale, *int64 #bias) -> (*int64 #result) {
    shifted:int64 = affine(*value, *scale, *bias)
    *result = _mul(shifted, shifted)
}
```

解释执行时，`score` 依次调用 `_mul → _add → _mul`。编译时，`v9` 展开 `affine`，通过 LLVM C++ 接口直接生成 `_score`。调用 `_score` 只需一次读写码发射。在本机 AArch64 示例中，乘加与平方分别对应 `madd` 和 `mul`。

```text
/lib/score/.param/[0,-1]    *int64 #value
/lib/score/.text/[1,0]      rwfunc    affine
/lib/score/.text/[2,0]      rwkernel  _mul
/lib/_score/.isa            cpu/arm/aarch64
/lib/_score/cpu/aarch64     [N]uint8
```

最后一行是编译产物，N 为机器码字节数。原函数仍在 `/lib/score`。装载和调用时会检查 `score` 与 `affine` 的来源时间戳，避免执行过期代码。详见[编译、装载与批量调用](v9/docs/runtime-data.md)。

## 应用场景

- [**控制台与命令行脚本**](tutorial/console/) 用八个小程序演示交互输入、文本与二进制管道、词频统计、文件检查和子进程，分别验证标准输出、标准错误和退出码。
- [**浏览器**](tutorial/web/01-counter.kv)用 `on wasm32` 函数创建页面、绑定点击事件和更新计数。在[教程 Playground](tutorial/README.md#浏览器) 中选择 `vid`，暂停和恢复该线程，查看右侧的 KVSpace。
- [**Web 服务**](tutorial/webserver/http_service.kv)用 KVLang 决定路由、状态码和响应内容。v9 将路径和方法判断融合到同一个读写码。[与 Lua、Go 对比](benchmark/web/)。
- [**数据库**](tutorial/README.md#数据库)用 KVSpace 原键保存表、建立索引、关联订单和汇总金额。也可以用 [SQLite 和 MySQL](tutorial/README.md#sqlite-与-mysql) 绑定参数、执行查询。
- [**音视频与信号处理**](tutorial/README.md#音视频与信号处理)对多声道 WAV 分块滤波，逐帧镜像 RGB 视频，按精确帧率计算亮度时间线。
- [**三叶结群岛**](tutorial/3d/islands/)是一款第三人称游戏。用键盘和鼠标操控骑士，收集三枚三叶结。[游戏主循环](tutorial/3d/islands/play.kv)每帧从 KVSpace 读取一次设备快照。可以先看[试玩录像](site/public/tutorial/3d/islands.mp4)，也可以设置 `KVSPACE_SRC` 后执行 `make play-knot-isles`。
- [**安道尔公主 · 星光独舞**](tutorial/3d/starlight/)用[同一段舞蹈](tutorial/3d/starlight/solo.kv)驱动不同骨架。KVLang [编排十个镜头](tutorial/3d/starlight/plan.kv)，Blender 渲染画面。[观看 19.8 秒短片](site/public/tutorial/3d/starlight.mp4)。
- [**三维图形**](tutorial/3d/)把颜色和深度写入 KVSpace。安装 Pillow 后运行 `python3 -B tutorial/3d/test.py --output-directory ./build/frames`，可绘制三幅图，逐像素比较两种着色方式并验证跨进程恢复。启用 CUDA 的 NVIDIA 环境可加 `--cuda` 对比两种网格生成方式。
- **deepx** 用 kvlang 定义模型结构与算子依赖，编译器可以按目标硬件选择融合范围。
- **byteseek** 通过 KVSpace 路径访问函数定义与数据，便于智能体检查程序和修改计算逻辑。

## 目录结构

```
kvlang/
├── runtimec3/            #676 C11 解释器与 rwkernel 装载
├── v9/                   rwfunc 融合及 LLVM 代码生成
├── kvlanglayout/         KVLang 语法、类型检查和程序布局（Rust）
├── rwkernellayout/       读写码实现源码与签名登记（Rust）
├── rwkernel/             C 读写码源码与宿主入口
├── stdlib/               标准库；stdlib/kvlang/spec/ 即规范
├── tutorial/             示例，同时是一致性测试套件
├── benchmark/            跨语言、跨后端性能基准
├── extruntime_tutorial/  扩展 runtime 示例：json（Go）、numpy（Python）
├── extensions/kvlang/    .kv 的 VS Code 语言支持
├── site/                 kvlang.com 源码
├── oldhero/              归档的 oldgo/、runtime/、runtimec/（#639）和 runtimec2/
├── docs/                 logo 与架构图
├── article/              设计随笔
└── ci/                   构建依赖
```

## 开始使用

### 安装

```bash
curl -fsSL https://raw.githubusercontent.com/array2d/kvlang/main/install.sh | sh
```

安装程序按平台选择 `linux-x86_64` 或 `darwin-arm64` 的**最新**发布包。Linux 装到 `/usr`，macOS 装到 `/usr/local`。使用 `libv9` 的版本在启动时会加载 LLVM 和 Clang，纯解释执行也需要安装匹配的动态库。

```bash
PREFIX=/opt/kvlang VERSION=v0.2.18 sh install.sh   # 覆盖前缀 / 指定版本
```

当前构建提供 `kvlang`、`kvlanglayout`、`rwkernellayout`、`kvspace` 和 `v9`。`bin/v9` 与 `runtimec3` 共用 `libv9.so`，macOS 上为 `libv9.dylib`。调用方可通过 [C 接口](v9/include/kvlang/v9.h) 在进程内编译并发布到原有 KVSpace。

### Quick Start（从源码）

在仓库根目录执行。将 `KVSPACE_SRC` 设为本地 KVSpace 源码目录，安装 C 工具链、CMake、Rust、C++23 编译器、Clang 和 LLVM 23 或更新版本的开发包。宿主读写码还需要 pkg-config、SQLite 3.37 或更新版本、json-c 0.19 或更新版本的静态库、libcurl、readline、zlib、静态库 libpng 1.6 和 SDL 2.0.18 或更新版本。CMake 会下载锁定版本的 cgltf 头文件。macOS 使用系统 OpenGL 框架和 Homebrew 的 `sdl2-compat`。Ubuntu 需要 `libegl-dev libgl-dev libopengl-dev libpng-dev libsdl2-dev` 和 OpenGL 驱动。渲染测试另需 Python 和 Pillow。pkg-config 能找到 mysqlclient 时，CMake 会构建 [MySQL 对接库](tutorial/README.md#sqlite-与-mysql)。

```bash
make kvlanglayout rwkernellayout runtimec3 v9 KVSPACE_SRC="$KVSPACE_SRC"
```

先将 C 读写码和函数定义写入同一个 KVSpace，再由 runtimec3 执行。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/kvlanglayout tutorial/cpu/01-basics/hello.kv "$store"
bin/kvlang run "$store" /lib/test
```

### 程序参数与原键绑定

`run` 只解析 `/lib/` 入口路径前的宿主选项。入口后的所有文本都交给程序，包括 `--`、`_` 和空字符串。下例逐行打印 `--help`、`two words` 和 `_`。

```sh
bin/kvlanglayout /dev/stdin "$store" <<'KV'
def show(*'[int64]'[]char/utf32 #arguments) -> (*uint8 #exitcode) {
    count:int64 = kvspace/_listlen(*arguments/)
    index:int64 = 0
    while (index < count) {
        println((*arguments)/{index})
        index = index + 1
    }
    *exitcode = 0
}
KV
bin/kvlang run "$store" /lib/show --help "two words" _
```

参数组从 `int64` 键 0 开始，值为 UTF-32 字符串，不包含入口名。没有参数时绑定空组。程序可以省略读参，此时调用方不能传入文本。程序正常结束时，必写的 `*uint8` 写参决定进程退出码。省略该写参时成功返回 0。

用 `bin/kvlang call "$store" /lib/tutorial/predict --read=/weights --write=/output` 直接绑定原键。先按顺序传读键，再传写键。可选位用 `_` 表示未绑定，既读又写的键只占写侧一位。两种入口都自动绑定固定路径。`call` 正常返回 0，写出的值留在目标键上。

`--pauseafterinstructions=N` 让解释器执行 N 条指令后暂停，进入子函数也算一条。每次调用独立计数。`run` 的选项放在入口前，`call` 和 `resume` 的选项放在函数路径或线程号后。暂停时向标准错误写 `paused vid=N`，返回 0。`bin/kvlang resume "$store" "$vid"` 沿用原绑定，只有正常完成才交付程序退出码。

要单独接收执行报告，可用 `bin/kvlang run "$store" --executionreportdescriptor=3 /lib/show hello 3>report`。指定的可写文件描述符须大于等于 3。第一行是 `started N`，第二行是 `paused N`、`done N CODE` 或 `error N`。此时宿主不向标准错误写线程提示。每次恢复可以重新指定报告通道。

给 `run`、`call` 或 `resume` 加 `--hot=N`，循环第 N 次回跳时会在进程内请求编译。无法融合的循环继续解释执行。默认只复用 KVSpace 中已有的有效产物。

用 `bin/kvlang discard "$store" "$vid"` 删除已暂停、完成或报错的线程，释放局部张量。调用方原键保留当前内容。每个线程同时只允许一个进程接手，收到暂停提示或原进程正常退出后再操作。

C 调用方用 `yieldvthread(&runtime, vid)` 交出线程。接手方先调用一次 `claimvthread(&runtime, vid)`，成功后再继续执行。命令行自动完成这两步。

用 `bin/kvlang run "$store" --pauseafterinstructions=0 /lib/test` 绑定实参并在第一条指令前暂停。调度器可经继承的双向文件描述符把多个 vid 顺序交给同一个 `bin/kvlang resume "$store" --channel=FD` 进程。每次发送一行十进制 vid，收到一行 `vid 状态码`。成功为 0，失败为负的错误号。标准输入输出仍归程序使用，关闭通道后进程退出。[CUDA 教程](tutorial/cuda/test.py) 提供了用套接字对提交请求的例子。

构建时显式传入 KVSpace 源码目录。构建会按 [deps.json](deps.json) 锁定的提交获取 [kvlangxvalue](https://github.com/array2d/kvlangxvalue)，供 kvlanglayout、rwkernellayout、runtimec3 和 v9 使用同一份 xvalue 库和头文件。[kvi](https://github.com/array2d/kvlangxvalue/tree/main/kvi) 与 [C、C++、Python 和 Rust 教程](https://github.com/array2d/kvlangxvalue/tree/main/tutorial) 也由该仓库维护。

```bash
make check-kvspace-head KVSPACE_SRC=/path/to/kvspace
make kvlanglayout rwkernellayout runtimec3 v9 KVSPACE_SRC=/path/to/kvspace
```

**后端**由链接期选择，不是由 DSN 选择。`KVSPACE` 给的是存储地址；`libkvspace` 只接受 `shm://`，其它 scheme 一律返回 NULL（没有运行期 dispatch，也没有 `dlopen`）。

## Language Guide

### 函数签名与原地更新

函数签名中，类型在前，参数名用 `#` 标记，写作 `类型 #参数名`。普通函数中，`*int64 #a` 通过 `*a` 访问调用方的键。同一个键只在签名的一侧出现一次。读参在 `->` 左侧，写参在右侧。

```kv
lib main/ {
    def add(
        *int64 #a, *int64 #b
    ) -> (*int64 #c) {
        *c = *a + *b
    }

    def add_to(
        *int64 #delta
    ) -> (*int64 #total) {
        *total = *total + *delta
    }
}

def test() -> () {
    total:int64 = main/add(7, 3)
    main/add_to(5) -> (total)
    println(total)
}
```

- **只写结果。** `add` 读取 `*a` 和 `*b`，每条正常返回路径都写入 `*c`，输出推导为 `W`。
- **原键读写。** `add_to` 只在写侧声明一次 `total`。每条正常返回路径都读取并写入该键，布局器推导为 `RW`。

第一次调用把局部槽 `total:int64` 初始化为 10，第二次调用把同一个槽更新为 15。局部槽声明用 `变量名:类型`，函数签名用 `类型 #参数名`。

### 十条铁律（先读这条）

1. 乘用 `×`、除用 `÷`。`*` 不是乘（是指针/解引用运算符）。`/` 不是除（是路径分隔符与注释标记）。
2. 没有 `int` / `float` / `char` 简写，也没有 `object`。数值写定宽（`int64`、`float64` 等），字符串写作 `[]char/<编码>`。用 `def Name/ { … }` 定义结构体，用 `r/:Name/ = {k=v}` 创建实例。
3. 赋值只用 `目标 = 表达式`，相等比较用 `==`。定义用 `->` 分隔读写形参，调用有可读写参时用 `->` 绑定全部写实参。
4. 每条指令一行最清晰；`;` 与换行等价（`a = 1; b = 2` 合法）。
5. 行注释用 `//`，可嵌套的块注释用 `/* */`。签名中的 `#参数名` 写在类型之后。
6. 字符串只有 `"…"`（转义）和 `r"…"` / `r#"…"#`（原始）。没有 `"""` 三引号、没有反引号。
7. 读参只读，可能更新的键只在写侧声明一次。普通函数的读写契约由布局器推导，显式标记必须可证明。
8. 数组类型带 `[]` 前缀，如 `a:[]int64 = [1, 2, 3]`。组名一律以 `/` 结尾，类型引用和实参也一样。空映射必须标明类型，如 `d/:'[]char/utf32'int64 = {}`。
9. `+` 只允许同类：字符+字符=拼接，数值+数值=相加；`"标签" + 数字` 会 TypeError。带标签打印用多参数：`println("answer =", n)`（自动空格）。
10. 函数通过写参传出结果。`def f(*int64 #x) -> (*int64 #result) { *result = *x + 1 }` 的调用 `y:int64 = f(3)` 将 4 写入 `y`。

### 程序结构

一个文件可以包含 `lib` 块、函数定义、结构体定义和指令。结构体定义写作 `def Name/ { … }`。库名必须以 `/` 结尾。`lib mylib/ { … }` 中的函数 `add` 位于 `/lib/mylib/add/`，调用写作 `mylib/add(...)`，无需 `import`。每个参数都必须带类型标注。

```kv
def test() -> () {
    total:int64 = 0
    i:int64 = 1
    while (i <= 5) {
        total = total + i
        i = i + 1
    }
    println(total)
}
```

用 `bin/kvlang run "$store" /lib/test` 调用 `def test()`，输出为 `15`。`if`、`while` 和 `for` 只能写在普通函数体内。

### 赋值与写参

```kv
x:int64 = 40 + 2
total:int64 = main/add(x, 3)
main/add_to(5) -> (total)
println(total)
```

无写参直接调用。写参全部只写（`w` 或 `W`）时放在 `=` 左侧。任一写参可读，就把全部写实参按声明顺序放在 `->` 后的括号里。未绑定的可选位用 `_` 占位。两种写法都绑定原键，KVSpace 的参数轴保持读参为负、写参为正。

调用要初始化局部标量，须保证每条正常返回路径都写入，且首次写入前不读该键。能独立产生单值的调用可以嵌入表达式，如 `println(main/add(7, 3))`。

**读参只读**，通过别名、成员或下标访问时也一样。读侧允许 `r`、`R`，写侧允许 `w`、`W`、`rw`、`rW`、`Rw`、`RW`。小写表示允许，大写还要求每条正常返回路径对已绑定键至少执行一次该操作。手写读写码默认左 `r` 右 `W`。先写后读也算读。

### 类型

用 `def 子类型 父类型` 声明单值类型。`[n]bit` 约束编码位宽，`[]bit` 接受任意位宽的单值。一个 `uint8` 是一个字节，`bool` 也占 8 位，只允许编码 0 和 1。读参可以接受子类型，`_copy` 两侧必须是同一具体类型。

```kv
def float4/e2m1 [4]bit
def float8/e4m3 [8]bit

def example() -> () {
    x:float4/e2m1 = 1.5
    v:[3]float4/e2m1 = [1.0, -1.0, 2.0]
    numeric:float8/e4m3 = 56.0
    raw:uint8 = 56
    xvalue/_setlangtype() -> (raw:float8/e4m3)
    println(xvalue/_bodylen(x), xvalue/_bodylen(v))
}
```

`example` 输出 `1 2`。4 位标量占一个字节的低 4 位。数组从低位开始，每字节存两个元素，末尾空余的高 4 位清零。浮点字面量必须有小数点。`numeric` 的编码是 `0x66`。`raw` 在原键上保留编码 `0x38`，按新类型解释为 `1.0`。仅可给当前栈帧已初始化且未取址的局部键原地改型。

### langtype：两型

每个值都有唯一的 **langtype**。每个形参在 `.param/` 下有一个类型为 **def langtype** 的定义键。普通函数每个参数只声明一种目标类型。读写码可以用 `|` 列举允许的类型，由实现分别处理。

### ndarray

一个 `ndarray` 的同型元素连续存放在一个 xvalue 中，`langtype` 记录形状与元素类型。一个 `map` 是一组可独立寻址的键。`data` 和 `data/` 可以同名共存，`data[1]` 按数组下标取值，`data/1` 按整数键取值。

```kv
def test() -> () {
    values:[]int64 = [7, 2, 9, 4]
    other:[]int64 = ndarray/_copy(values)
    other = ndarray/_set(1, 99)
    axes:[]int64 = ndarray/_shape(other)
    println(values[1], other[1], ndarray/_numel(other), axes[0])
}
```

输出为 `2 99 4 4`。`a:[5]int64 = ndarray/_fill(7)` 初始化 5 个元素，`[+]int64` 允许原地变形。常用算法见 [ndarray 标准库](stdlib/ndarray/algorithms.kv)。`map` 是原生类型。[stdlib/map.kv](stdlib/map.kv) 提供顶层函数 `from_ndarray` 和 `append`，用于整数键和整数值。

### map、成员访问与 struct

map 和结构体都属于 xvaluegroup。定义名和声明名以 `/` 结尾。后续访问只写一个分隔符，如 `names/a`。动态成员写作 `names/{key}`。

```kv
def test() -> () {
    names/:'[]char/utf32'int64 = {}
    names/a = 10
    key:[]char/utf32 = "a"
    value:int64 = names/{key}
    numbers/:'int64'int64 = {}
    numbers/200 = value
    println(numbers/200)
}
```

运行结果是 `10`。每个路径段有自己的类型。`numbers/200` 的末段是整数，`names/200` 的末段是字符串。元组和复杂对象不能作键。

结构体定义写作 `def Point/`，名称末段不能以 `_` 开头。这里用普通函数初始化两个字段。

```kv
def Point/ {
    x:int64=0
    y:int64=0
}
def set_point(*int64 #x, *int64 #y) -> (*Point/ #point) {
    (*point)/x = *x
    (*point)/y = *y
}
def test() -> () {
    p/:Point/ = set_point(3, 4)
    println(p/x, p/y)
}
```

运行结果是 `3 4`。原型位于 `/lib/Point/`，类型引用写作 `Point/`，传递整组写作 `p/`。调用方声明 `p/:Point/`，函数通过 `(*point)/x` 访问原键的成员。

### 指针

局部变量 `x:T` 的 `vthread/_abskey(x)` 返回 `*T`，值体保存原键的二进制绝对路径。用 `*p` 读写原键。组名保留末尾的 `/`，例如 `vthread/_abskey(point/)`，成员通过 `(*p)/x` 访问。中缀 `&` 表示按位与。

`vthread/_vid()` 返回 `uint64` 线程号，`vthread/_stackid()` 返回 `uint32` 栈帧号。`vthread/_stackkey()` 返回当前帧目录的 UTF-32 文本，例如 `/vthread/@uint64:42/@uint32:2/`。用 `kvlang/_printstack(vthread/_vid())` 查看当前线程栈。

`base/k` 访问字面键 `k`，`base/{k}` 取变量 `k` 的值作键，指针基座写成 `(*p)/{k}`。

### 控制流（仅限 rwfunc 体内）

```kv
if (c) { … } else if (c2) { … } else { … }
while (c) { … }
for (e in arr) { … }        // 遍历 ndarray
break / continue
return                      // 无返回值
```

用 [`for (fahr in data/)`](tutorial/cpu/03-control/for.kv) 遍历 map 的值。末尾的 `/` 标识组。用 [`for (character in *text)`](stdlib/string/index/trie.kv) 遍历 UTF-32 字符串，每次得到一个 `char/utf32` 码点。`kvlanglayout` 将控制流转换为 `_goto`、`_branch` 等指令。

### 操作符

| 类别 | 符号 |
|------|------|
| 算术 | `+` `-` `×` `÷` `%` |
| 一元前缀 | `-` `!` `√`（sqrt） `&`（绝对地址） `*`（解引用） |
| 比较 | `==` `!=` `<` `>` `<=` `>=`（及 `≠` `≤` `≥`） |
| 逻辑 / 位运算 | `&&` `\|\|` `!` 及 `&` `\|` `^` `<<` `>>` |

> `÷`：两侧均 int → 整除（`7÷2`=3）；任一侧 float → 浮除（`7.0÷2`=3.5）。
> `/` 保留用于路径与注释；`*` 是指针/解引用运算符，不是乘。

### 内建函数

`runtimec3` 内建整数算术、比较、逻辑、位运算和复制。解释器处理 `_goto`、`_branch` 和 `_return`，支持条件分支、`while` 循环和递归。以下是语言与扩展接口的分类，各发行版的支持范围不同。

**算术 / 比较 / 逻辑 / 位：** `add`(`+`) `sub`(`-`) `mul`(`×`) `div`(`÷`) `mod`(`%`) `pow` `sqrt`(`√`) `exp` `log` `neg` `abs` `sign` `min` `max`；`eq` `neq` `lt` `gt` `le` `ge` `and` `or` `not` `bitand` `bitor` `bitxor` `shl` `shr`
**类型构造：** `bool` `int8` … `int64` `uint8` … `uint64` `float32` `float64` `char/utf32` `char/utf8` `char/ascii`；容器构造 `map/_new` `ndarray/_fill` `struct/_new`
**`ndarray/`**  `_at` `_copy` `_fill` `_numel` `_reinterpret` `_reshape` `_set` `_shape` `_slice`

**`xvalue/`**  `_bodylen` `_langtype`

**`string/`**  `_char` `_cmp` `_concat` `_encode` `_find` `_formatint` `_len` `_ord` `_slice`。加载 [stdlib/string/manipulation.kv](stdlib/string/manipulation.kv) 后可用 `(value:int64, valid:bool) = string/parseint64(text, 10)` 解析整数。
**`kvspace/`**  `_listat` `_listlen`
**`time/` / `time/duration/` / `random/`：** `now` `sub` `add` `before` `after`；`nanos` `millis` `seconds` `minutes` `hours` 及各 `as_*` 形式；`uint64` `int63` `intn`
**`vthread/`**  `_abskey` `_stackid` `_stackkey` `_vid`

`runtimec3` 只访问 KVSpace。宿主通过 `stdio/` 处理标准流。依次加载 [stdlib/stdio/print.kv](stdlib/stdio/print.kv) 和 [stdlib/print.kv](stdlib/print.kv) 后，`print` 和 `println` 写标准输出，`stdio/printerror` 和 `stdio/printerrorln` 写标准错误。[stdlib/stdio/stream/input.kv](stdlib/stdio/stream/input.kv) 提供 `stdio/stream/readline`、`stdio/stream/readbytes` 和 `stdio/stream/isterminal`。

```kv
def test() -> () {
    if (stdio/stream/isterminal(0)) { stdio/printerror("name? ") }
    (line:[]char/utf32, hasline:bool) = stdio/stream/readline()
    if (hasline) {
        println("Hello", line)
    } else {
        stdio/printerrorln("End of input")
    }
}
```

`stdio/stream/isterminal(0)` 判断标准输入是否为终端，传 1 或 2 分别检查标准输出和标准错误。`stdio/stream/readline()` 去掉行尾换行符。空行返回 `("", true)`，输入结束返回 `("", false)`，读取错误会中止执行。需要用 C 风格格式串写标准输出时，调用 `stdio/_printf`。

[二进制管道](tutorial/console/copy_bytes.kv)用 `data:[]uint8 = stdio/stream/readbytes(limit)` 读取至多 `limit` 个字节。上限必须为正，短读后继续，只有空数组表示输入结束。`print(data)` 原样写出字节。

按不同元素类型解释相同字节使用 `ndarray/_reinterpret`，字符串转码使用 `string/_encode`。[标准库](stdlib/) 用 KVLang 组合这些操作。

### 完整示例

```kv
def test() -> () {
    s:[]char/utf32 = "hello"
    n:int64 = string/_len(s)
    println(n)                  // 5

    a:[]int64 = [1,2,3,4]
    acc:int64 = 0
    i:int64 = 0
    while (i < ndarray/_numel(a)) {
        e:int64 = ndarray/_at(a, i)
        acc = acc + e
        i = i + 1
    }
    println(acc)                // 10

    d/:'[]char/utf32'int64 = {}
    d/a = 10
    x:int64 = d/a
    println(x)                  // 10
}
```

面向 LLM 的一页语法速览见 [`stdlib/kvlang/kvlangbrief.kv`](stdlib/kvlang/kvlangbrief.kv)。

## Tutorial

[教程索引](tutorial/README.md) 包括[八个控制台程序](tutorial/console/)、[三个浏览器示例](tutorial/web/)、[五个 Web 服务示例](tutorial/webserver/)、[数据库](tutorial/database/)、[音视频与信号处理](tutorial/media/)、[三维图形与动画](tutorial/3d/)、[271 份 CPU 文件](tutorial/cpu/)和[四个 CUDA 示例](tutorial/cuda/)。另有 21 份[待修复用例](tutorial/pending/)，可用 `tutorial/test.py --pending --kvspace=shm:///tmp/tutorial` 单独复测。可以先看[循环](tutorial/cpu/03-control/while.kv)、[原键就地更新](tutorial/cpu/12-struct/09-ptr-param-mutate.kv)和[快乐数](tutorial/cpu/08-leetcode/202_happy_number.kv)。[LeetCode](tutorial/cpu/08-leetcode/) 的 88 份题解单独成组。

构建 KVLang 后可单独验证一道题。

```bash
python3 tutorial/test.py --kvspace=shm:///tmp/tutorial --filter=08-leetcode/202_happy_number.kv
```

[混合执行](tutorial/cuda/02-mixed.kv) 用 CPU 做乘法和减法，调用 CUDA 做加法。没有 GPU 时，先用 `make rwkernelcuda KVSPACE_SRC="$KVSPACE_SRC"` 构建[发布工具](tutorial/README.md#直接发布-cuda-读写码)，再用 `python3 -B tutorial/cuda/test.py --layout-only` 检查四份示例的布局。在支持的 NVIDIA 机器上运行 `make test-cuda KVSPACE_SRC="$KVSPACE_SRC"`，即可构建 CUDA 发射器并执行四例。

跨进程共享显存时，在独立终端运行 `bin/kvlang holder "$store"`。执行进程可用 `--pauseafterinstructions=N` 暂停，再用 `bin/kvlang resume "$store" "$vid"` 继续。[CUDA 教程](tutorial/README.md#跨进程恢复显存张量)演示如何让三个进程接力完成点积。最后一次回传前须保持 holder 运行。

复用显存张量前，可用 `bin/kvlang holder "$store" --check /weights` 检查原键。只有当前 holder 仍持有该键记录的分配时，检查才通过。重启 holder 后需要重新上传权重。

## Benchmark

[跨语言基准](benchmark/README.md) 包括十个程序，每个程序运行三档规模。每行对比 KVLang 纯解释、v9 自动融合、C、Rust 和 Python。两组 KVLang 使用独立的 KVSpace，只有自动融合组调用 v9，由它遍历 `/lib/` 选择函数和区域。

十个 case：`binary_search`、`binary_trees`、`fib`、`hash_table`、`iops`、`k_nucleotide`、`matmul`、`nqueens`、`prime_sieve`、`quicksort`。

```bash
python3 benchmark/run.py -k iops --no-write
python3 benchmark/run.py --check-fusion
python3 benchmark/run.py --show
```

case、计时约定、CSV 字段见 [benchmark/README.md](benchmark/README.md)。

## 规范

语言的规范性定义在 [`stdlib/kvlang/spec/`](stdlib/kvlang/spec/)，以 kvlang 书写、kvlanglayout 落进 `/lib/kvlang/spec/…`。它是唯一事实源；本 README 为衍生。

| 卷 | 内容 |
|----|------|
| [00-导言](stdlib/kvlang/spec/00-导言/) | 范围、规范用语、阅读约定 |
| [01-词法](stdlib/kvlang/spec/01-词法/) | 源码结构、词法单元、注释、标识符、路径字面量、字面量、运算符与优先级 |
| [02-kvspace模型](stdlib/kvlang/spec/02-kvspace模型/) | 地址空间、结构域、寻址与命名、C ABI、XValue head 线格式、数组两种形态、指令布局、vthread、系统变量 |
| [03-类型系统](stdlib/kvlang/spec/03-类型系统/) | 种类与定宽类型、langtype、map 容器、成员访问、ptr、struct、head 三正交维、wire 布局、字符串编码 |
| [04-layout语义](stdlib/kvlang/spec/04-layout语义/) | 指令架构、指令槽编码、函数与写槽、控制流及其降级、layout 流水线与 ABI、诊断 |
| [05-runtime语义](stdlib/kvlang/spec/05-runtime语义/) | 执行模型、成员访问、函数调用、内建操作与 C 调用接口 |
| [06-编译器语义](stdlib/kvlang/spec/06-编译器语义/) | 核心与扩展编译器的契约：前端算子/后端算子、后端绑定、算子版本化 |
| [附录](stdlib/kvlang/spec/附录/) | 唯一权威文法：程序结构、类型表达式、指令、表达式、控制流、内建函数 |
| [设计理由](stdlib/kvlang/spec/设计理由/) | 非规范动机说明：存算分离、程序即数据结构、代码层级、如何设计一门语言 |

stdlib 与 spec 的渲染视图发布在 [kvlang.com/stdlib](https://kvlang.com/stdlib/)。

## License

MIT — see [LICENSE](LICENSE)
