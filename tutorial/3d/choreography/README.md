# 满城星火

公主踏入浅水，接住一颗星。星在手边变成一只蓝燕，绕过塔楼的灯火，又落回她的指尖。舞段长 24 秒，节拍为三拍子。

打开 [perform.kv](perform.kv)，从 `choreography/perform` 开始读。它没有读参，一次生成五个连续数组。时间轴每秒 48 帧，第一帧编号为 0。

| KVSpace 键（按名称排序） | float64 形状 | 负责的动作 |
| --- | --- | --- |
| `/cameras` | [1152,11] | 机位、视点、视野、光圈、焦面、横滚和镜头编号 |
| `/choreography` | [1152,34] | 身体重心、转身、手臂、视线和表情 |
| `/fabric` | [1152,12,6] | 从腰部到裙边的十二圈弹性响应 |
| `/footsteps` | [1152,2,6] | 两脚的落点、姿态和入水冲量 |
| `/swallow` | [1152,12] | 星光轨迹、蓝燕飞行、收翅、停栖和鸣叫 |

[舞姿](dance.kv)、[脚步](footsteps.kv)、[裙摆](cloth.kv)、[摄影](camera.kv)和[飞行](swallow.kv)各自计算一条轨道。它们共用标准库的[缓动和弹簧](../../../stdlib/animation/timing.kv)与[轨迹插值](../../../stdlib/animation/trajectory.kv)。在 Blender 中取数时，每个数组通过 `kvlang call` 绑定到原键，`choreography/output` 把字节写到标准输出。

## 验证动作

按[构建说明](../../../README_CN.md)编译 KVLang。在仓库根目录执行以下命令。每次制作使用独立的输出目录。

```bash
scene=tutorial/3d/choreography/blender
output="$(mktemp -d)/choreography"
python3 -B "$scene/produce.py" "$output" --verify
```

[制作工具](blender/produce.py)先登记读写码，再布局 KVLang。它先解释执行，将六个计算函数交给 v9 融合，最后再次调用同一入口。验证要求每个数组长度符合签名、数值有限、两次执行逐字节一致。只做这一步需要 Python 标准库和已构建的 KVLang。

## 查看三维场景

使用 Blender 4.5 LTS。沿用上一步的 KVSpace，先检查接触，再导出两个可编辑的静态场景。

```bash
store="shm://$output/library"
blender -b --factory-startup --python-exit-code 1 -P "$scene/contacts.py" -- "$store"
blender -b --factory-startup --python-exit-code 1 -P "$scene/render.py" -- \
    "$output/poses" --store "$store" --device CPU --blend --frames 825 1147
```

[接触检查](blender/contacts.py)逐帧筛选可能相交的物体，再检查网格三角形。检查范围包括两侧手脚、袖子和发带、肢体和裙撑、蓝燕和人物。停栖时允许鸟足接触指尖。

打开 `0825.blend` 看俯拍的裙摆，打开 `1147.blend` 看落鸟。场景内有独立的相机、灯光、服饰、发束与建筑。移动 `Move Andor` 可以整体移动公主。要改变动作，请编辑 KVLang 函数并重新生成数组。

### 使用自己的角色

`contacts.py`、`render.py` 和 `produce.py` 均接受 `--portrait /path/to/character.blend`。省略时使用教程自带的人物。外部角色只读取名为 `Portrait` 的网格，材质和贴图应打包在文件中。面向本地负 Y 轴，Z 轴向上，以米为单位，头部原点在面部中线、两眼高度附近。网格包括颈部、脸和前发，后发、冠饰和耳坠由场景装配。

从图像生成的原始三维模型需要先对齐并绑定五个形态键。眨眼用 `Blink`，水平和垂直注视用 `Look across` 和 `Look up`，表情用 `Smile` 和 `Wonder`。[角色装配](blender/andor.py)从同一份编舞读取表情，忽略外部文件的动画。个人原画、模型和声轨留在本机。

## 渲染整片

完整制作还需要支持 H.264 的 FFmpeg。Apple 芯片用 `METAL`，支持 OptiX 的 NVIDIA 显卡用 `OPTIX`，也可指定 `CPU`。脚本在新的目录里生成两次入水的流体缓存、所有 PNG 帧和 `choreography.mp4`。每帧为 2560 × 1080，最多采样 36 次。

```bash
python3 -B tutorial/3d/choreography/blender/produce.py "$(mktemp -d)/choreography" --render METAL
```

默认生成无声影片。加上 `--soundtrack /path/to/mix.wav` 可合入恰好 24 秒的 PCM 波形音频。实时程序从 KVSpace 播放同一份音频可用[音乐标准库](../../README.md#音乐播放)。

## 拖动动画时间轴

只查看动作时可以跳过离线渲染。沿用“验证动作”的 `scene`、`output`，先烘焙入水镜头，再打开一个新的 Blender 进程。

```bash
store="shm://$output/library"
for impact in 48 586
do
  blender -b --factory-startup --python-exit-code 1 -P "$scene/simulate.py" -- "$output/water" 320 "$store" "$impact"
done
blender --factory-startup -P "$scene/render.py" -- "$output/preview" \
    --store "$store" --device CPU --timeline --water "$output/water" --start 825
```

拖动时间轴即可检查任一姿态。七个标记对应七个镜头。动作由当前 Blender 进程里的脚本更新，单独保存的场景只保留当前姿态。完整渲染过的目录已有 `water/`，可直接用最后一条命令打开。

## 画面如何生成

[人物](blender/andor.py)用足迹解算腿部姿态。[裙装](blender/costume.py)将弹簧响应映射到布片、刺绣和珠饰，并让裙摆绕开膝盖与小腿。[长发](blender/tresses.py)用 42 束主发和两条飘带解算惯性、发长和身体碰撞，每秒推进 96 步。每束 341 根细发沿主发弯曲，截面方向随时间连续变化。发根跟随头部，发束中段逐渐散开，发梢叠加由转身动作驱动的起伏。第 612 至 719 帧适合检查转身时发梢的延迟，第 720 至 935 帧能从上方看到发束和裙摆的相对运动。[水面](blender/pool.py)叠加脚步产生的波纹，两次近景使用 [Mantaflow 液体模拟](blender/simulate.py)。[快门](blender/shutter.py)在同一镜头内采样相邻姿态，生成运动模糊。最终画面由 Blender Cycles 离线光线追踪。
