# 自主进化机器人：kvlang 的终极场景

> **能力目标**：机器人面对从未训练过的场景，通过自分析、设计函数与任务流、
> 自设计模型函数、训练迭代权重或调整任务流，经过若干次尝试，持续提高该类场景的成功率，
> 全程无需外界辅助，完成自我更新迭代。

---

## 一、问题的本质

这是一个**闭环自主学习**问题，需要同时具备：

| 能力 | 说明 |
|------|------|
| 新颖性感知 | 识别出当前场景超出已有能力边界 |
| 自我反思 | 读取自身代码和历史执行记录，分析能力缺口 |
| 代码生成 | 设计新函数、新任务流，写入执行系统 |
| 自监督训练 | 无人类标注，从自身尝试中生成训练信号 |
| 在线权重更新 | 训练新参数，不停机，不依赖外部训练集群 |
| 策略评估与切换 | 对比新旧策略，原子性切换，支持回滚 |

传统系统之所以做不到，根本原因是**代码和状态分离**：代码在二进制文件里，状态在进程内存里，两者都对 AI 不透明、不可写。

---

## 二、kvlang 如何使能这个能力

kvlang 的设计恰好对应了每一个需求：

```
新场景触发
    │
    ▼
感知层：perceive(scene) → /vthread/<vtid>/scene_vec
    │
    ▼
自分析层：分析能力缺口
    读 /func/robot/           ← 当前已有哪些函数（自己的代码）
    读 /vthread/历史/         ← 过去类似场景如何失败（执行历史）
    → /vthread/<vtid>/gap     ← 分析结果写回 KV
    │
    ▼
设计层：生成新任务流
    写 /func/robot/policy_v{n}     ← 新策略函数
    写 /func/robot/task_flow_v{n}  ← 新任务流
    （热编译：kvlang layoutrwkernel --hot 立即生效，无需重启）
    │
    ▼
自训练层：在机器人自身尝试中生成训练信号
    执行 task_flow_v{n}
    → /vthread/<vtid>/outcome  ← 结果（成功/失败/部分成功）
    → /sys/heap/robot/replay   ← 经验回放缓冲区
    自监督训练：train(replay) → /sys/heap/robot/weights_v{n}
    │
    ▼
评估层：成功率是否提升？
    evaluate(policy_v{n}, weights_v{n}, scene_class)
    → /vthread/<vtid>/success_rate
    │
    ├─ 未收敛 → 回到设计层，调整任务流或继续训练
    │
    └─ 收敛 → 切换主入口
                kv set /func/main '{"entry":"task_flow_v{n}"}'
                ← 原子切换，旧版本仍在 KV 可回滚
```

---

## 三、每一步与 KV 路径的对应关系

### 3.1 自分析：读自身

```
# 读取当前所有策略函数
kv list /func/robot/

# 读取最近 10 次失败的执行状态
kv list /vthread/
→ 过滤 /vthread/<vtid>/done = {"status":"fail"} 的记录
→ 读 /vthread/<vtid>/scene_vec  比较与当前场景的相似度
→ 读 /vthread/<vtid>/gap        过去分析的失败原因

# AI 看到的是结构化路径树，不是日志文件
```

**关键点**：AI 读自身历史不需要日志解析，KV 路径即是结构化数据库。

---

### 3.2 设计层：写新代码

```kv
# AI 生成的新策略函数，直接写入 /func/
def policy_v3(scene_vec:tensor, weights:tensor) -> (action:tensor) {
    encode(scene_vec, weights) -> embedding
    attention(embedding) -> context
    decode(context, weights) -> action
}

# AI 生成的新任务流
def task_flow_v3(scene:tensor) -> (outcome:bool) {
    perceive(scene) -> scene_vec
    policy_v3(scene_vec, /sys/heap/robot/weights_v3) -> action
    execute(action) -> outcome
    replay_push(scene_vec, action, outcome) -> ()
}
```

写入方式：
```bash
kvlang layoutrwkernel --hot robot_policy_v3.kv   # 热编译写入 /func/
# 或未来支持：
kv set /func/robot/policy_v3 "$(cat policy_v3.kv)"  # 直接 set 触发编译
```

---

### 3.3 自训练：在线权重更新

```
/sys/heap/robot/weights_v{n}   ← 当前权重（tensor handle）
/sys/heap/robot/replay         ← 经验回放缓冲区
/sys/heap/robot/optimizer      ← 优化器状态（Adam moments 等）

训练循环（也是一个 kvlang 函数）：
def self_train(n_steps:int) -> (loss:tensor) {
    sample_batch(replay) -> (states, actions, rewards)
    forward(states, weights_v{n}) -> logits
    policy_gradient_loss(logits, actions, rewards) -> loss
    backward(loss, weights_v{n}) -> grads
    adam_step(grads, optimizer) -> weights_v{n+1}
    kv set /sys/heap/robot/weights_v{n+1} weights_v{n+1}
}
```

训练本身也是 kvlang 程序，跑在同一个 VM 上，不需要单独的训练进程。

---

### 3.4 评估与原子切换

```
# 新旧策略并行评估（两个 vthread 同时跑）
/vthread/eval-old/success_rate = 0.62
/vthread/eval-new/success_rate = 0.81

# 新策略更好，原子切换
kv set /func/main '{"entry":"task_flow_v3"}'

# 旧版本仍在 /func/robot/task_flow_v2，随时可回滚
kv set /func/main '{"entry":"task_flow_v2"}'
```

---

## 四、与传统机器人学习架构的对比

| 维度 | ROS + PyTorch | kvlang |
|------|--------------|--------|
| 代码更新 | 停机 → 重新部署 → 重启 | `kv set` 热更新，毫秒生效 |
| 执行状态可读 | 需要自定义 topic/service | `/vthread/` 路径直接读 |
| 训练与推理分离 | 两个独立进程，需通信 | 同一 VM，同一 KV 空间 |
| 版本管理 | 手动 git tag 或文件备份 | `/func/policy_v1`, `v2`, `v3` 天然版本化 |
| 崩溃恢复 | 重新开始或从 checkpoint 恢复 | 从 KV 当前状态继续，无需 checkpoint |
| 自我修改代码 | Python exec()，副作用复杂 | `kv set /func/...`，干净隔离 |
| 人类干预 | 需要重新训练或硬编码规则 | `kv set /vthread/<vtid>/action "override"` |

---

## 五、当前缺失的能力（路线图）

要真正实现上述场景，kvlang 还需要：

| 能力 | 状态 | 计划 |
|------|------|------|
| 热编译（写入文本自动编译为指令树） | ❌ 未支持 | `kvlang layoutrwkernel --hot` |
| 自监督训练算子（policy gradient, PPO） | ⚠️ 部分（基础算子已有） | 补充 RL 算子到 op-plat |
| 经验回放缓冲区（/sys/heap/replay） | ❌ 未支持 | heap-plat 扩展 |
| 新颖性检测函数 | ❌ 未支持 | 需要 embedding 距离算子 |
| 多策略并行评估（A/B vthread） | ✅ 已支持 | vthread 调度已有 |
| 权重版本管理（/sys/heap/weights_vN） | ⚠️ 手动 | heap-plat 支持版本快照 |
| LLM 驱动的代码生成（design 层） | ❌ 外部依赖 | LLM 作为 op-plat 后端 |

---

## 六、这为什么在 kvlang 上比在其他系统上更自然

其他系统做这件事，需要在系统之外搭建一套"元系统"（meta-system）来管理代码版本、读取执行状态、协调训练与推理。

kvlang 不需要元系统——**路径树本身就是元系统**：

```
/func/           ← 代码库（可写）
/vthread/        ← 执行历史（透明）
/src/            ← 源码存档（可追溯）
/sys/heap/       ← 权重仓库（版本化）
```

AI 用同一套 `kv get/set/list` 接口完成：读自身代码、分析执行历史、写新代码、切换策略——这正是"**代码即数据，执行即路径**"的含义。
