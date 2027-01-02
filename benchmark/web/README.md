# Web 服务基准

用同一个[请求端](load/main.go)测试 [KVLang](../../tutorial/webserver/http_service.kv)、[Lua](service.lua) 和 [Go](service.go) 服务。KVLang 分别使用全新的 KVSpace 测解释执行和 v9 自动融合。每组都在本机用 HTTP/1.1 长连接收发数据。

## 复跑

先按[构建说明](../../README_CN.md)构建 KVLang。还需要 Go、Python 3、C 工具链、Make、curl、shasum 和 OpenSSL 开发文件。macOS 使用 Homebrew 的 `openssl@3`，Ubuntu 使用 `libssl-dev`。

```bash
make benchmark-web
make benchmark-web BENCHMARK_OPTIONS="--requests 10000 --connections 1 16 --warmup 20 --repetitions 5 --output /tmp/web.csv"
```

首次运行在 `build/benchmark-web/` 安装 Lua 5.4.8、LuaRocks 3.12.2 和 lua-http 0.4。Go 二进制和两个 KVSpace 随本轮测试结束删除。终端摘要输出到标准错误，逐轮 CSV 默认写到标准输出。用 `--output` 指定文件后，全部校验通过才写入。原有算法基准的快照保持独立。

## 对比条件

- 四组服务轮换启动顺序，每次只运行一组。服务监听 IPv4 回环地址的动态端口。每个连接同一时间只等待一个响应。
- `GET /health` 返回 `200` 和 `ok`。`POST /echo` 返回 `200` 和 1,024 字节原文。每个请求体带独立编号，包含零字节和非文本数据。请求端逐条核对状态码、长度、字节和长连接。
- 计时前核对查询串、HEAD、空正文、404 和 405。随后每条连接预热 20 次，所有连接就绪后开始计时。默认每组每轮共 5,000 次计时请求，测 1 和 16 条连接，各跑三轮。构建、布局、编译、启动和预热不计时。
- KVLang 的宿主用 libevent 处理连接，逐个把完整请求交给同一个 KVLang 执行线程。测试会验证 v9 把 `webserver/route` 与三个被调用函数融合，收发仍由宿主处理。Lua 使用 lua-http 和 cqueues。Go 使用 net/http，将 `GOMAXPROCS` 设为 1，`debug.SetMaxThreads(8)` 限制运行时创建的系统线程总数。请求端独立运行。
- 每轮吞吐量等于完成的请求总数除以墙钟时间。延迟按请求排序，取第 50、95、99 百分位，单位为微秒。摘要逐项取各轮中位数。结果反映本机回环、长连接和指定实现的组合，跨网络、TLS 和多核服务需单独测量。
