# 从 KVLang 的 rwfunc 到 CUDA 读写码

## on

[首页程序](../../../README_CN.md) 的 `square` 指定了 `on gpu/nvidia`，`show` 仍在 CPU 执行。可在有 NVIDIA GPU 的 Linux 主机上，从仓库根目录直接运行首页示例测试。先按 [CUDA 教程](../../../tutorial/README.md) 配置 CUDA 开发环境，准备 KVSpace 和 deepx-heap-cuda 源码。

```sh
make all KVLANG_CUDA=ON KVSPACE_SRC="$KVSPACE_SRC" DEEPX_HEAP_CUDA_SOURCE="$DEEPX_HEAP_CUDA_SOURCE"
packages=$(mktemp -d)
python3 -m pip install --only-binary=:all: --target "$packages" apache-tvm==0.25.0.post1 apache-tvm-ffi==0.1.12 nvidia-cuda-runtime==13.0.96
python3 -B tutorial/cuda/test.py --v9 --tvmpackages "$packages"
```

测试从两份 README 核对并取出程序，建立独立的 KVSpace，登记读写码并启动显存持有进程。它先验证缺少产物会报错，再编译发布 `square`，运行 `show`，核对输出 `16.0`，并在暂停后换进程恢复。最后验证 TVM 拒绝以 CPU 为目标的定义。

若已有布局好的 KVSpace、已发布的 `cuda/_fill4` 和运行中的 `bin/kvlang holder "$store"`，可以单独执行这两步。

```sh
python3 -B workspace/676/tvm/compile.py "$store" square --publish --packages "$packages"
bin/kvlang run "$store" /lib/show
```

在 RTX 2060 上，`/lib/square/.target` 保留 `gpu/nvidia`，`/lib/_square/.isa` 记录 `gpu/nvidia/sm_75`，设备代码位于 `/lib/_square/gpu/sm_75`。编译器逐个检查参与融合的函数。每个函数的目标都须覆盖实际设备。发布前检查函数时间、设备符号和参数顺序，执行前再核对来源和架构。

## 独立对照

[example.kv](example.kv) 的 `transform` 在每个下标调用 `affine`，再对返回值求平方。[compile.py](compile.py) 把这两层 rwfunc 合并成一次 CUDA 启动。修改源文件中的算式或数组长度并重新运行，就能看到中间表示和设备代码随之改变。

```text
example.kv
  → kvlangLayoutFile → 临时 KVSpace
  → kvlangLayoutVisitFunction → 参数、控制流和读写指令
  → 验证逐元素循环 → 内联标量 rwfunc
  → TVM 张量表达式 → PrimFunc → 分块与线程绑定
  → TVM CUDA 源码 → nvcc → cubin → GPU
```

## 复现

在 KVLang 仓库根目录准备好 `make runtimec3` 的构建产物。前端只用 Python 标准库。后端使用 Linux、Python 3.10、可用的 NVIDIA 驱动和 `/usr/local/cuda/bin/nvcc`。本次在 GeForce RTX 2060 上使用 CUDA Toolkit 12.6，TVM 的预编译包另需 CUDA 13 运行库。把依赖装在单独目录，避免替换主机的软件包。

在前端机器上执行以下命令，将 `host` 换成可通过 SSH 登录的 GPU 主机。已有依赖时直接指定远端的 `packages` 路径，跳过安装。

```sh
cd workspace/676/tvm
host=user@gpu.example.org
packages=$(ssh "$host" 'mktemp -d /tmp/kvlang-tvm.XXXXXXXX')
ssh "$host" "python3 -m pip install --only-binary=:all: --target '$packages' apache-tvm==0.25.0.post1 apache-tvm-ffi==0.1.12 nvidia-cuda-runtime==13.0.96"
output=$(mktemp -d)
python3 compile.py example.kv transform --host "$host" --packages "$packages" --output "$output"
cat "$output/transform.tir"
cat "$output/transform.cu"
```

两端在同一台 Linux GPU 机器上时可省去 `--host`，此时 `--packages` 为本机依赖目录。TVM 与其外部函数接口包需要成对安装，实测换成 `apache-tvm-ffi==0.1.16` 会在装载 TVM 时缺少符号。

输出目录保存调度后的 `transform.tir`、交给 NVIDIA 编译器的 `transform.cu` 和实际执行的 `transform.cubin`。编译目标来自设备 0 的计算能力。每次执行都在独立 KVSpace 中用固定种子生成输入，以 `kvlang call` 计算参考值。后端只收到计算计划和输入数据。前端按字节比对全部结果，只有一致才输出产物。

## 编译规则

- 布局层负责解析、类型与读写效果推导。入口接受同长度的一维定长 `float64` 数组，多个只读输入和一个只写输出。每个参数使用独立存储。
- 本例的入口签名是 `r, r, r → w`。布局层保守地允许循环执行零次。编译器另外检查正长度、从零开始、上界等于数组长度、每次加一、每轮恰好在同一下标写回一次。由此可以把迭代分给独立线程。只看 `w` 无法推出全覆盖。
- 标量函数 `affine` 的签名是 `R, R, R → W`。函数体限于单次赋值、复制、浮点常量、加减乘和非递归的标量调用。全局路径、读旧输出、跨下标访问、额外控制流及未支持的算子均报错。
- 双精度字面量按原始位型传递。实测使用十进制文本输出极小量时，TVM 0.25.0.post1 会将 `1e-20` 写为零。设备端使用 `__longlong_as_double` 还原，另以 1003 个含极小常量的输入验证过逐位一致。
- 参照 TileLang 的线程映射，每块 128 个线程。由 TVM 拆分循环并生成尾部条件。1003 个元素需要 8 个线程块，最后 21 个线程不写入。关闭乘加融合以保持与两次独立浮点运算相同的舍入步骤。
- 参照 DeepX 的 `rwkernel/tool/tilelang_forward.py`，用读写位置命名参数并核对生成的设备签名。示例的设备符号是 `transform_kernel`，四个指针依次对应 `values`、`scales`、`biases`、`result`。直接调用 TVM，运行时无需安装 TileLang。

## 实测

按元素数递增排列，所有比较均使用相同输入下的 KVLang 结果。

| 元素数 | 源程序变化 | 逐位一致的元素数 |
| ---: | --- | ---: |
| 128 | 循环内直接计算加乘与平方，恰好一块 | 128 |
| 257 | 改为乘后减去偏置，再加浮点常量 2.0 | 257 |
| 1003 | 原始示例，内联 affine 后平方 | 1003 |

对原始示例另用 CUDA 驱动直接装载保存的 cubin，按上述顺序传入四个指针。1003 个结果逐位一致，尾部 21 个位置的预填字节保持不变。反汇编中每个有效线程执行三次全局读取、两次双精度乘法、一次双精度加法和一次全局写回。

`compile.py` 的发布范围限于定长一维 `float64` 数组、单个输出及可验证的逐元素加减乘。独立对照模式用 CPU 解释结果验证设备代码，不写入发布入口。

## 批量验证

[kernels.kv](kernels.kv) 覆盖多种元素类型、分支、归约、索引、量化、推理和训练计算。[sweep.py](sweep.py) 从实际布局结果生成 TVM 程序。在上面的环境执行下列命令。第一条同时对照 KVLang 仓库中的原生 CUDA 内核，第二条单独验证浮点归约顺序。

```sh
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/default" --native
python3 -B sweep.py --host "$host" --packages "$packages" --output "$output/order" --ordering
```

[逐项覆盖报告](coverage.md) 列出 154 个 KVLang 样本的验证结果、91 组静态 CUDA 入口和 300 个生成入口的对应关系，也提供 13 种数组类型单元素读取的独立复现方法。最值得先看的两个反例是部分写入保留旧值与并行求和改变结果。
