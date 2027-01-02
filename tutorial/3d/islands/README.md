# 三叶结群岛 · Knot Isles

操控骑士穿过三座海岛，收集三枚金色三叶结。第二座桥缺了四块木板。起跳太晚会掉进海里，角色会回到上一个收集点。

[观看实机录像](../../../site/public/tutorial/3d/islands.mp4) · [打开主循环](play.kv) · [查看设备键](https://kvlang.com/zh/kvtree/#/device/)

## 运行

按[源码构建说明](../../../README_CN.md#quick-start从源码)准备开发环境。需要有图形桌面、OpenGL 3.3 核心模式或更新版本、四倍多重采样和 SDL 2.0.18 或更新版本。macOS 使用系统 OpenGL 4.1 和 Homebrew 的 `sdl2-compat`。Ubuntu 使用 `libsdl2-dev`。首次构建时 CMake 下载 cgltf。运行游戏无需 Python 或 CUDA。

在 KVLang 仓库根目录执行。下面假设 KVSpace 源码在相邻目录。

```bash
make play-knot-isles KVSPACE_SRC=../kvspace
```

已经完成构建时，可直接执行 `bash tutorial/3d/islands/play.sh`。默认使用临时 KVSpace，退出后删除。若要在另一个终端检查设备状态，先显式指定一个独立的 KVSpace 地址。

```bash
export KVSPACE="shm://$(mktemp -d)/islands"
printf '%s\n' "$KVSPACE"
bash tutorial/3d/islands/play.sh
```

| 操作 | 控制 |
| --- | --- |
| 退出 | Escape |
| 重新开始 | R |
| 跳跃 | Space |
| 相对镜头移动 | WASD 或方向键 |
| 转动镜头 | 按住鼠标左键拖动 |
| 拉近或拉远镜头 | 滚轮 |

计时从第一次移动开始，拿到第三枚金结时停止。窗口失去焦点时清空按住状态，游戏暂停推进。窗口和显卡资源由当前宿主持有，打开窗口期间无法用 `--pauseafterinstructions` 跨进程暂停。关闭窗口后可以再使用普通的暂停与恢复流程。

## 一帧如何运行

1. [窗口库](../../../stdlib/device/window.kv)的 `window/poll()` 从宿主收集事件，按虚拟线程号写入 `/device/`。窗口尺寸和鼠标坐标以窗口逻辑像素为单位。
2. [控制函数](controls.kv)用[键盘](../../../stdlib/device/keyboard.kv)和[环绕控制器](../../../stdlib/graphics/window/orbit.kv)读取这一帧，计算移动、重力、碰撞、收集和重生。
3. [环绕相机](../../../stdlib/graphics/camera.kv)生成透视矩阵，[日光](lighting.kv)定义光源矩阵。[绘制函数](draw.kv)先绘制光源视角的深度，再绘制天空、海面、地形、角色和界面。风车和骑士都使用 KVLang 计算的变换。
4. `window/display(/device/)` 交换显示缓冲区。四倍多重采样和深度测试在独立帧缓冲中完成，窗口只接收最终颜色。窗口关闭后，宿主释放网格与图形上下文，清空该线程的按键和鼠标状态，窗口的 `open` 和 `focused` 都变为 `false`，保留 `renderer`。

`/device/` 是设备状态的公共入口。下表按路径排序，`{vid}` 是虚拟线程的 `uint64` 编号。例如线程 8 读取 W 键时，实际路径为 `/device/keyboard/@uint64:8/down`，数组下标为 26。

| KVSpace 路径 | 成员 |
| --- | --- |
| `/device/keyboard/@uint64:{vid}/` | `down`、`pressed`、`released` 各为 `[512]bool`，下标为 SDL 扫描码 |
| `/device/mouse/@uint64:{vid}/` | 相同的三个数组各为 `[5]bool`，顺序为左、中、右、后退、前进。另有 `x`、`y`、`movementx`、`movementy`、`wheelx`、`wheely` |
| `/device/window/@uint64:{vid}/` | `open`、`focused`、`width`、`height`、`seconds` 和 `renderer` |

同一帧多次查询得到相同的状态。`down` 表示当前按住。`pressed` 和 `released` 分别记录自上一次轮询以来的按下和松开，快速点按时两者可以同时为真。

## 从模型到 KVSpace

[资源加载](assets.kv)使用 [gltf 库](../../../stdlib/graphics/gltf.kv)和[解码读写码](../../../rwkernel/gltf/_decode.c)。`gltf/load` 读取静态模型。`networld/fs/readbytes` 只读一次角色文件，[graphics/clip](../../../stdlib/graphics/window/mesh.kv) 调用 `gltf/animation` 按动画名采样并上传顶点。网格编号、样本数和每秒采样数一起保存在 `graphics/Clip/`。同一个角色可以有任意多个片段，各自选择采样密度。

```kv
(*scene)/running/ = graphics/clip(/device/, landscape/, knight, "Running_A", 24)
```

在[绘制时](draw.kv)把动作片段和经过的秒数传给 `graphics/loopframe`，得到同一网格的编号和帧号。调整采样密度只需要改加载语句。阴影和颜色使用同一次取帧的结果。

```kv
(*character, *frame) = graphics/loopframe((*scene)/running/, (*player)/time)
```

支持自包含的 glTF 2.0 二进制文件（GLB）、三角网格、基色、单张嵌入式 PNG、节点变换和每顶点四个关节权重。动画支持 LINEAR 和 STEP。外部文件引用、多张基色贴图、形变目标和 Draco 压缩不在当前范围内。

`[帧数,顶点数,12]float32` 中的每个顶点依次存放位置、单位法向、颜色和纹理坐标四组三元数。最后一组的第三个数表示是否使用贴图。角色按姿态预采样，内存用量随采样数线性增长。上传后每帧只选择姿态和更新变换。在本例中 v9 编译三叶结的参数网格，OpenGL 编译独立的 GLSL 文件。

## 验收

在仓库根目录完成 `make all KVSPACE_SRC=../kvspace` 并安装 Pillow 后，执行 `python3 -B tutorial/3d/test.py --window`。测试检查骨骼姿态、贴图、错误输入、跳跃、重生、通关、实际窗口绘制及退出清理。Linux 可安装 `xvfb`、`xauth` 和 `xdotool`，在独立的虚拟显示器上追加键盘与鼠标事件测试。运行 `xvfb-run -a -s "-screen 0 1280x720x24" python3 -B tutorial/3d/test.py --window --x11-input`。

## 素材

- 骑士来自 Kay Lousberg 的 [KayKit Adventurers](https://github.com/KayKit-Game-Assets/KayKit-Character-Pack-Adventures-1.0/tree/672074b73ba276876a19e8816ecdc5241817ab47)。移除可选手持装备，保留待机、奔跑、跳跃和庆祝动作。[CC0 许可](models/knight-LICENSE.txt)
- 房屋、风车、城堡、旗帜、树木和岩石来自同一作者的 [KayKit Medieval Hexagon Pack](https://github.com/KayKit-Game-Assets/KayKit-Medieval-Hexagon-Pack-1.0/tree/84fa4e91af6a88989be7c99e0891cede11f2ca38)。将 Blender 导出的模型与本关卡的海岛和桥梁组合，风车叶片单独旋转。[CC0 许可](models/landscape-LICENSE.txt)
- 界面文字使用 [Inter](../../../site/public/inter-LICENSE.txt)。录像在 NVIDIA GeForce RTX 2060 上直接采集游戏窗口，无音轨。
