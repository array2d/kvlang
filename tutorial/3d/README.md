# 三维图形与动画

先画[一个三角形](raster/triangle.kv)，再让[两个三角形互相遮挡](raster/depth.kv)，最后用 8,192 个三角形组成[三叶结](trefoil/render.kv)。三叶结可以直接调用手写着色器，也可以[从 KVLang 函数编译着色器](trefoil/shader.kv)。两条路径都在 Apple M4 和 NVIDIA RTX 2060 上验证过。[NVIDIA 版](trefoil/nvidia.kv)还可以用 CUDA 生成相同的参数网格。

运行 `python3 -B tutorial/3d/test.py --layout-only` 可逐个检查各场景。用 `--scene` 选择 `animation`、`islands`、`raster` 或 `trefoil`，每个场景都使用独立的 KVSpace。去掉 `--layout-only` 可在安装 Pillow 后核对实际图像。用 `--window` 打开游戏窗口，或用 `--cuda` 验证 NVIDIA 曲面网格。

## 代码放在哪里

[图形标准库](../../stdlib/graphics/)负责相机、变换、网格、材质、模型与绘制。[动画标准库](../../stdlib/animation/)按时间采样轨迹和骨架。[窗口](../../stdlib/window/)、[键盘](../../stdlib/keyboard/)、[鼠标](../../stdlib/mouse/)和[音乐](../../stdlib/music/)各自成库。读写码分别在 [opengl](../../rwkernel/opengl/)、[gltf](../../rwkernel/gltf/)、[image](../../rwkernel/image/) 与 [device](../../rwkernel/device/) 下。

| 学习顺序 | 示例 | 可以验证什么 |
| --- | --- | --- |
| 1 | [三角形](raster/triangle.kv)与[遮挡](raster/depth.kv) | 顶点颜色插值与深度测试 |
| 2 | [基础着色器](raster/shader.kv) | 两个 `on gpu` 函数编译出的图像和手写 GLSL 一致 |
| 3 | [三叶结](trefoil/render.kv)与[环绕观察](trefoil/orbit.kv) | 曲面网格、光照、着色器和 CUDA 计算 |
| 4 | [三叶结群岛](islands/) | 同一个窗口中响应输入、播放角色动画并绘制阴影 |
| 5 | [坐标轨迹](animation/trajectory.kv)与[骨骼采样](animation/skeleton.kv) | 任意时刻取样，换骨架复用动作 |
| 6 | [满城星火](choreography/)与[星光独舞](starlight/) | 从程序编舞到镜头、衣料与角色表情 |

以下命令都在仓库根目录执行。每次用一份新的 KVSpace 即可独立检查一个场景。

```bash
python3 -B tutorial/3d/test.py --scene raster
python3 -B tutorial/3d/test.py --scene trefoil
python3 -B tutorial/3d/test.py --scene islands --window
python3 -B tutorial/3d/test.py --scene animation
```

## 画出第一帧

按[构建说明](../../README_CN.md#quick-start从源码)构建后，在仓库根目录执行。标准输出只写 PNG，标准错误显示实际渲染设备名。前两幅图使用相同的颜色插值程序，第三幅图换用曲面着色器。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,string/manipulation,math,networld/fs/binary,graphics/camera,gltf/gltf,graphics/material,graphics/render,surface/surface,graphics/transform}.kv tutorial/3d/raster/{triangle,depth}.kv tutorial/3d/trefoil/render.kv
do
  bin/kvlanglayout "$source" "$store" >/dev/null
done
bin/kvlang run "$store" /lib/raster/triangle tutorial/3d/raster/color.{vert,frag} > triangle.png
bin/kvlang run "$store" /lib/raster/depth tutorial/3d/raster/color.{vert,frag} > depth.png
bin/kvlang run "$store" /lib/raster/depth tutorial/3d/raster/color.{vert,frag} reverse > reverse.png
cmp depth.png reverse.png
bin/v9 compile "$store" /lib/surface/triangulate
bin/kvlang run "$store" /lib/trefoil/knot tutorial/3d/trefoil/knot.{vert,frag} > knot.png
```

`reverse` 对调远近两组三角形的提交顺序，遮挡结果应保持不变。深度图以左上角为原点。近处 `depth[120,140]` 为 0.5625，远处 `depth[120,210]` 为 0.84375，背景为 1。

[参数网格](../../stdlib/surface/surface.kv) 接收三项单精度数据，依次为列数、行数和传给着色器的第三个分量。行列数为 1 到 16,777,216 之间的整数，单精度序号在这个区间内逐个精确可表示。边界坐标由序号直接除以总格数得到，最后一条边恰好为 1。每格分成两个三角形，每个顶点一行，写槽形状为 `[6 × 列数 × 行数,3]float32`。三叶结将第三个分量用作管半径。群岛游戏与三叶结都调用 `surface/grid`，v9 可以完整融合其中的 `surface/triangulate`。

## 从 KVSpace 到屏幕坐标

```kv
camera/:graphics/Camera/ = {}
material/:graphics/Material/ = graphics/material((*arguments)/0, (*arguments)/1)
vertices:[3,6]float32 = raster/corners()
(color:[+]uint8, depth:[+]float32, renderer:[]char/utf32) = graphics/draw(camera/, material/, vertices)
print(image/_encodepng(color))
```

[graphics](../../stdlib/graphics/camera.kv) 计算行主序的透视矩阵。`Camera/` 的 `x`、`y` 和 `distance` 给出相机位置，相机朝负 Z 轴看，`horizontal` 和 `vertical` 控制两个方向的投影比例。`Material/` 把两个阶段的源码分别保存在 KVSpace 字节数组里。暂停在绘制之前时，另一个进程可从这些键恢复，无需重读文件。

[opengl/_drawtriangles](../../rwkernel/opengl/_drawtriangles.c) 每三行顶点组成一个三角形。每行依次存放若干组三个 `float32`，对应顶点着色器从位置 0 开始的 `vec3` 属性。每个实际读取的属性都要有对应的列。绘制时只绑定一个统一变量 `uniform mat4 transform`。[顶点着色器](trefoil/knot.vert)把曲面参数映射为三维位置和法线，[片元着色器](trefoil/knot.frag)计算材质和光照。

OpenGL 负责绘制。驱动在 macOS 的 CGL 或 Linux 的 EGL 上下文中编译 GLSL 3.30。每次调用结束时释放上下文。颜色写入 `[高,宽,4]uint8`，按红、绿、蓝、透明度排列。深度写入 `[高,宽]float32`。直接调用读写码时，深度和设备名可以用 `_` 省略。[image/_encodepng](../../rwkernel/image/_encodepng.c) 将三通道或四通道颜色数组编码为 `[]uint8`。

[深度示例](raster/depth.kv)可交换前后两个三角形的绘制顺序。用 `python3 -B tutorial/3d/test.py --scene raster --output-directory build/frames` 导出颜色和深度。`depth.float32` 是从 KVSpace 原键读出的 240 行、320 列单精度数，左上角是第 0 行第 0 列。教程页可逐点检查，近处为 0.5625，远处为 0.84375，空白处为 1。

## 用 KVLang 编写第一个着色器

[基础着色器](raster/shader.kv)只有两个函数。`raster/vertex` 将三维点乘以投影矩阵，传递每个顶点的颜色。`raster/fragment` 获得插值后的颜色，写出不透明的像素。沿用上一段的存储和三角形，用两份独立的材质绘制同一帧。

```bash
bin/rwkernelglsl register "$store"
bin/kvlanglayout tutorial/3d/raster/shader.kv "$store"
bin/rwkernelglsl compile "$store" /lib/raster/vertex /lib/raster/fragment --write=/simple/
bin/kvlang call "$store" /lib/raster/shaded --read=/simple/ > shaded.png
cmp triangle.png shaded.png
```

## 用两种方式定义三叶结的着色器

**直接调用手写 GLSL。** 上面的 `trefoil/knot` 从参数接收独立的 [knot.vert](trefoil/knot.vert) 和 [knot.frag](trefoil/knot.frag)。`graphics/material` 把源码读入 `graphics/Material/`，`graphics/draw` 调用读写码 `opengl/_drawtriangles`，由 OpenGL 依次完成顶点处理、光栅化与片元着色。此路径不需要 `rwkernelglsl`。

**把 KVLang 编译成 GLSL。** [shader.kv](trefoil/shader.kv) 用四个 `on gpu` 普通函数描述同一曲面。顶点函数 `trefoil/vertex` 调用 `trefoil/curve`，沿中心线取 32 个样本计算遮挡。片元函数 `trefoil/fragment` 调用 `trefoil/stripe`，用屏幕空间导数控制条纹边缘，再计算漫反射和高光。

沿用上面的 `store`。先登记着色器内建运算的签名，再布局普通函数。编译时两个入口依次指定顶点和片元阶段。

```bash
bin/rwkernelglsl register "$store"
bin/kvlanglayout stdlib/graphics/sight.kv "$store"
bin/kvlanglayout tutorial/3d/trefoil/shader.kv "$store"
bin/rwkernelglsl compile "$store" /lib/trefoil/vertex /lib/trefoil/fragment --write=/generated/
bin/kvlang call "$store" /lib/trefoil/shaded --read=/generated/ > generated.png
cmp knot.png generated.png
```

[`rwkernelglsl`](../../tool/glsl/) 从 KVSpace 读取函数和它们调用的辅助函数，核对 `.src`、`.param/`、`.text/`、`.target`。生成的 GLSL 3.30 以 `[]uint8` 存在 `/generated/vertex` 和 `/generated/fragment`。两种材质都可传给同一个 `trefoil/shaded`，由 OpenGL 驱动完成图形程序的编译与链接。

- 顶点读参依次是一个或多个 `*[3]float32` 属性和最后一个 `*[4,4]float32` 变换矩阵。第一个写参 `*[4]float32` 对应裁剪空间位置 `gl_Position`。
- 其余顶点写参与片元读参按参数位逐一同型连接，允许不同的 `#` 注释名。片元只有一个 `*[4]float32` 颜色写参。两个阶段都要求写参的效果为 `W`。
- 这个编译器支持单精度标量、向量构造、常量下标、矩阵变换、单结果辅助函数和定界计数循环。循环从整数常量开始，以 `index < 常量` 控制，每轮末尾加一。起点和上界必须能用有符号 32 位整数表示。`glsl/_fwidth` 仅限片元阶段。超出支持范围时编译报错。

## 绕着三叶结观察

在桌面执行 `bash tutorial/3d/trefoil/view.sh`。按住鼠标左键拖动改变视角，滚轮调整远近，按 R 复位，按 Esc 退出。启动脚本直接从 KVSpace 编译顶点和片元函数，材质、窗口与几何体都只准备一次。

[相机](../../stdlib/graphics/camera.kv)根据目标、水平角、俯仰角和距离生成变换矩阵。[观察方向](../../stdlib/graphics/sight.kv)用矩阵的第 0、1、3 行把投影后的坐标转回世界空间中的视线。相机转到正侧面时也能算出高光。[鼠标控制](../../stdlib/graphics/orbit.kv)和[网格上传](../../stdlib/graphics/mesh.kv)由群岛游戏和三叶结共用。

[trefoil/snapshot](trefoil/orbit.kv) 使用同一个相机离线绘制。运行 `python3 -B tutorial/3d/test.py --scene trefoil --output-directory build/frames` 可以在 `build/frames/orbit.webp` 查看按行排列的 36 个视角。每隔 10° 核对两种着色器的颜色和深度，网页从这组图中选择对应的角度。

## 在 NVIDIA 上对照 CUDA 与 v9

按 [CUDA 构建说明](../README.md#cuda)启用 CUDA。沿用上面的 `store`。v9 将 `surface/triangulate` 编译为 CPU 读写码，`rwkernelcuda` 将独立的 [CUDA 实现](trefoil/_surfacegrid.cu)交给 `nvcc`。两个版本都生成 24,576 行顶点。

```bash
bin/rwkernellayout "$store" nvcc tutorial/3d/trefoil/_surfacegrid.cu
bin/kvlanglayout tutorial/3d/trefoil/nvidia.kv "$store"
bin/rwkernelcuda publish "$store" /lib/cuda/_surfacegrid --launch=192,1,1,128,1,1,0
bin/kvlang holder "$store" --statistics &
holder=$!
```

看到 `holder ready` 后，在同一终端执行。CUDA 通过 `cuda/_h2d` 接收三个网格参数，生成的顶点经 `cuda/_d2h` 显式回传，再交给同一条 OpenGL 管线。同一设备上两种网格和两种着色器的四个组合都应产生相同的图像。

```bash
bin/kvlang run "$store" /lib/trefoil/nvidia tutorial/3d/trefoil/knot.{vert,frag} > cuda.png
bin/kvlang call "$store" /lib/trefoil/accelerated --read=/generated/ > cuda-generated.png
kill -TERM "$holder"
wait "$holder"
cmp knot.png cuda.png
cmp knot.png cuda-generated.png
```

## 操控三维世界

先看[实机录像](../../site/public/tutorial/3d/islands.mp4)。设置 `KVSPACE_SRC` 后，在仓库根目录执行 `make play-knot-isles`。按 WASD 或方向键移动，按空格跳过断桥，按住鼠标左键拖动镜头，滚轮缩放，R 重新开始，Escape 退出。

读[主循环](islands/play.kv)时，先看 `window/poll()` 怎样写入 `/device/`，再看[角色控制](islands/controls.kv)怎样读取同一帧的键盘和鼠标。最后从[资源加载](islands/assets.kv)跟到[镜头](../../stdlib/graphics/camera.kv)与[逐帧绘制](islands/draw.kv)。[游戏说明](islands/)列出了设备键、模型格式和验收方法。

## 按时间采样

[轨迹示例](animation/trajectory.kv)按任意顺序查询三维坐标。先用 `animation/validatepath` 核对时间，再用 `animation/position` 采样。第一行和最后一行给出两端切线的参考点。相邻两行的时间相同表示跳切，切换后的第一个采样点使用落点，同一时刻禁止出现第三行。

## 换角色复用动作

[转身](animation/skeleton.kv)把同一段动作交给三关节舞者和四关节机器人。调用者提供角色与秒数，`/movement/turn` 是函数签名声明的固定读键。任意次序采样都能得到同一姿态。

```kv
def turn(*skeleton/Topology/ #character, *float64 #seconds, [2,3,4]float64 /movement/turn) -> (*skeleton/Pose/ #pose) {
    *pose/ = skeleton/pose(*character/, /movement/turn, 1.0, *seconds)
}
```

[骨架库](../../stdlib/skeleton/skeleton.kv)用 `skeleton/bind` 做一次绑定。父关节排在子关节前，根编号为 0，父编号为 -1。`offsets` 按模型静止时的统一坐标轴记录从父关节到子关节的位移，根存初始坐标，Z 轴向上。`rotations` 是各关节静止时在模型坐标系中的单位四元数，顺序为 x、y、z、w。`joints` 按动作通道顺序列出目标关节编号，第一项必须是根。没有独立通道的挂件随父关节移动。

动作数组形状为 `[帧数, 1 + 通道数, 4]float64`。每帧第一行记录以根初始高度为单位的平移，第四项留空填 0。其余各行存相对父关节的旋转增量，使用同一静止坐标轴。平移做线性插值，四元数先对齐符号再插值、归一化。时间从 0 开始，小于帧数除以采样频率，末帧保持到区间结束。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/skeleton/skeleton.kv "$store"
bin/kvlanglayout tutorial/3d/animation/skeleton.kv "$store"
bin/kvlang run "$store" /lib/dance/record
bin/v9 compile "$store" /lib/skeleton/forward -Werror=partial-fusion
bin/kvlang call "$store" /lib/dance/perform --write=/dancer/ --write=/automaton/
```

在 0.5 秒处，两个角色的末端分别位于 `(0.25, 1.5, 1)` 和 `(0.5, 2.3, 2)`。每组的 `coordinates` 和 `rotations` 按目标关节顺序连续存放，每关节占 3 和 4 个数。不同腿长的落脚约束、皮肤绑定及衣料碰撞由角色和场景处理。

## 从动作到短片

[星光独舞](starlight/)把角色、动作与镜头分开。给 [solo](starlight/solo.kv) 一副骨架和一个时刻，它读取固定的动作键并返回关节姿态。[plan](starlight/plan.kv) 编排十个镜头。`python3 -B tutorial/3d/starlight/test.py` 会生成排练输入，核对 1,188 帧的六组输出。

[满城星火](choreography/)用 KVLang 编排一段 24 秒的独舞。先验证 v9 融合前后的五组运动数据，再用 Blender 检查蓝燕落指、裙摆与发带的接触，最后渲染七个镜头。

## 自动验收

[渲染测试](test.py)使用 Python 和 Pillow 解码输出，复核投影、颜色、深度、绘制顺序、错误输入和跨进程恢复。构建 `bin/rwkernelcuda` 后运行 `python3 -B tutorial/3d/test.py --output-directory ./build/frames`。可追加 `--expect-renderer "Apple M4"` 锁定设备，或在 NVIDIA 上追加 `--cuda --expect-renderer "RTX 2060"`。无显卡的 Linux 环境可用 `EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1` 指定 Mesa 软件渲染。测试逐字节比对两种路径的颜色和深度，输出原版与生成版图像，以及 `generated.vert` 和 `generated.frag`。仅检查布局、GLSL 生成和 v9 编译时使用 `--layout-only`。
