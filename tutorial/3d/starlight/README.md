# 安道尔公主 · 星光独舞

[观看短片](../../../site/public/tutorial/3d/starlight.mp4) · 19.8 秒 · 每秒 60 帧。打开教程页的 [plan.kv](https://kvlang.com/zh/tutorial/#/3d/starlight/plan.kv) 可按镜头跳转。

给定角色和时间，返回这副骨架此刻的姿态。[solo.kv](solo.kv) 的入口如下。

```kv
def solo(*skeleton/Topology/ #character, *float64 #seconds, [1188,21,4]float64 /movement/solo) -> (*skeleton/Pose/ #pose) {
    *pose/ = skeleton/pose(*character/, /movement/solo, 60.0, *seconds)
}
```

调用者传入骨架和秒数。`/movement/solo` 是签名中的固定读键，存放每秒 60 帧的动作。第一条通道保存按站立髋高归一化的根位移，其余 20 条通道保存局部旋转，四元数按 x、y、z、w 排列。输出以模型坐标表示，包含每个关节的位置和朝向。换角色时更换[骨架与通道绑定](characters.kv)，两次采样之间不需要推进状态。

[plan.kv](plan.kv) 接受角色控制通道，调用[表情](expression.kv)、[衣料](cloth.kv)、[镜头](camera.kv)和[蓝燕](swallow.kv)四个函数。第 18.08 秒的一对关键点给出蓝燕跳切前后的坐标。[轨迹库](../../../stdlib/animation/trajectory.kv)按时间二分查找，可向前或向后采样。

## 本机排练

在仓库根目录构建好 KVLang 后运行以下命令。只需 Python 标准库。

```bash
python3 -B tutorial/3d/starlight/test.py
```

测试用根位移和转身生成输入，采样两副骨架。它检查十个镜头的起始帧号、所有数值的有效性，以及 1,188 帧的六组结果在解释执行和 v9 融合后是否逐字节一致。

## 接入自己的动画

```bash
python3 -B tutorial/3d/starlight/test.py --input-directory /path/to/tracks
```

[轨道入口](tracks.kv)从指定目录读取两个按行连续存放的小端 float64 文件。

| 输入文件（按名称排序） | 形状 | 内容 |
| --- | --- | --- |
| `channels.float64` | `[1188,73]` | 摄影与服装使用的角色控制通道。第 0 列是秒数，第 1 至 3 列是根位移，第 4 列是朝向。通道布局与角色绑定有关。 |
| `solo.float64` | `[1188,21,4]` | 根位移和 20 条关节旋转轨道 |

播放器展示用实际舞蹈和角色渲染的成片。排练输入只用于验证计算。原始录像、模型和逐帧渲染缓存由创作者本地保存。若要从零开始生成一段可直接用 Blender 渲染的动画，请看[满城星火](../choreography/)。
