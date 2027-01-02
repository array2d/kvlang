# KVLang 教程

[在线查看](https://kvlang.com/zh/tutorial/)时可同时阅读代码和查看结果。切换同一场景内的源码时，影片继续播放。终端记录来自实际运行，预期输出取自测试断言。

[控制台与命令行脚本](console/)提供八个示例，涵盖团餐登记、过滤与编号、保留末行、词频统计、二进制拼接、文件报告和运行外部命令。示例共用一份 KVSpace，运行 `python3 -B tutorial/console/test.py` 可按字节核对管道输入输出与退出码。

[浏览器](#浏览器)用 KVLang 创建页面、处理点击和勾选，并在右侧检查本次运行的 KVSpace。

[Web 服务](#web-服务)包含五个网络程序。用本机回环地址练习 TCP、HTTP 服务、客户端、请求头和 v9 融合，再与 Lua 和 Go 做相同负载下的对比。

[数据库](#数据库)在 KVSpace 中建表，换进程查订单，按商品汇总金额。也可以用 [SQLite 与 MySQL](#sqlite-与-mysql) 做参数化查询。

[音视频与信号处理](#音视频与信号处理)对 WAV 做低通滤波，按时间提取 RGB 视频每一帧的平均亮度。

[音乐播放](#音乐播放)从 KVSpace 中的 WAV 字节播放单条音轨，可以独立使用，也可以放进窗口主循环。

[三维图形与渲染](#三维图形与渲染)从投影、遮挡、着色器与 CUDA 网格生成，走到可用键盘和鼠标操作的[三叶结群岛](3d/islands/)。

[cpu/](cpu/) 有 16 组共 271 份文件，支持解释执行和 v9 对照。[cuda/](cuda/) 有四个示例，展示 CPU 与 NVIDIA GPU 怎样协同执行。[pending/](pending/) 保留 21 份[待修复用例](#待修复用例)，按原分组单独复测。

从[循环求和](cpu/03-control/while.kv)看读参和写参，再看[就地修改调用者的坐标](cpu/12-struct/09-ptr-param-mutate.kv)。想直接做题，可从 [LeetCode 202 快乐数](cpu/08-leetcode/202_happy_number.kv) 开始。

## 控制台与命令行脚本

在仓库根目录执行。先按名称加载普通函数，再把筛选出的行交给第二个进程编号。预期输出为 `1 茶 2` 和 `2 茶 4`。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,stdio/stream/input,string/manipulation,flag/parse,string/index/trie}.kv tutorial/console/*.kv
do
  bin/kvlanglayout "$source" "$store" >/dev/null
done
printf '茶 2\n咖啡 1\n茶 4\n' | bin/kvlang run "$store" /lib/console/filter 茶 | bin/kvlang run "$store" /lib/console/number_lines
```

- [stdio/stream](../stdlib/stdio/stream/input.kv) 的 `stdio/stream/readline()` 返回行和是否读到数据。`stdio/stream/readbytes(limit)` 允许短读，空数组表示结束。用 `stdio/stream/isterminal(0)` 判断是否显示提示。
- [flag](../stdlib/flag/parse.kv) 的 `flag/parse(arguments/, definitions/)` 返回选项组、位置参数组和诊断字符串。用 `{"--lines=", "--help"}` 依次声明带值选项和开关，按声明序号检查是否出现。带值选项只切第一个等号，或原样取下一项。扫描到独立的 `--` 后只收位置参数。诊断非空时停止使用解析结果。见 [tail](console/tail.kv)。
- [string/index](../stdlib/string/index/trie.kv) 用 `string/index/insert(text) -> (index/, position, inserted)` 分配从零开始的稳定编号。`string/index/find(index/, text)` 未命中返回 `-1`。文本作为值保存，可以包含斜杠、零字节和共享前缀。见 [word_frequency](console/word_frequency.kv)。

## 浏览器

打开[计数器](web/01-counter.kv)，点击一次 `+1`，再点 `pause`。把 `_listen` 的最后一个实参从 `1` 改成 `2`，把按钮文字改成 `+2`，点 `run`。新页面从零开始。切回原来的 `vid`，点 `resume`，再点一次按钮，计数就从 1 变成 2。还可以试[复选框](web/02-checklist.kv)和[订单](web/03-order.kv)。

- `run` 按当前源码布局并新建线程。也可按 Ctrl 或 ⌘ 加 Enter。每次运行独立保存一份 KVSpace。
- `pause` 暂停所选线程。浏览器事件在两次回调之间暂停，解释执行的 CPU 程序可以停在循环中。
- `resume` 从暂停处继续执行所选线程。编辑器里的改动只在下一次 `run` 时生效。下拉菜单列出当前示例的线程号和状态。切换示例或刷新页面会释放这些现场。

页面函数写在 `lib page/`，以 `on wasm32` 结尾的签名指定 WebAssembly 目标。`page/mount` 创建页面并初始化状态，事件函数接收一个 `*int64` 参数。[六个读写码](../rwkernel/browser/dom/)只操作各自预览里的元素。`/lib/browser/document/` 表示对预览文档的访问，`/lib/browser/state/` 保存页面状态，`/lib/browser/event/step` 保存事件参数。展开右侧的短值可以看到 xvalue 的头、值体和属性。

CPU 示例由 WebAssembly 中的 runtimec3 解释执行。站点构建时按依赖装载并核对预期输出，验证通过的示例才显示运行按钮。试着把[循环](cpu/03-control/while.kv)的上限调大，暂停后展开 `/vthread/` 查看栈和当前指令。

### 本地运行

准备 Rust、支持 WebAssembly 的 Clang、CMake、Python 3 和 Node.js 20 或更新版本。macOS 使用 Homebrew 的 `llvm`。从仓库根目录运行以下命令，打开开发服务器的 `/zh/tutorial/#/web/01-counter.kv`。

```bash
rustup target add wasm32-wasip1
cd site
npm ci
npm run dev
```

`npm run dev` 和 `npm run build` 会先执行 `make webassembly`。构建站点后，在安装 Chrome 和 Python Playwright 的环境中从仓库根目录运行 `python3 -B tutorial/web/test.py`。本机同时构建过 `make all` 时，加上 `--compare-native` 可逐字节对比 [#714](https://github.com/array2d/kvlang/issues/714) 的 24 个 xvalue，报告写入 `build/webassembly/numerics.json`。

## Web 服务

在构建好的仓库里运行 `python3 -B tutorial/webserver/test.py`。测试创建临时 KVSpace，在本机用动态端口验证五个程序。先解释执行，再让 v9 自动编译。两轮都会核对响应状态和正文，还会故意延迟一条连接的请求体，确认其余连接仍然能完成。

### 运行一个服务

下面的命令启动[路由服务](webserver/http_service.kv)，处理四个请求后退出。先用 `rwkernellayout` 登记 C 读写码，再按依赖顺序加载 KVLang 程序。省略 `bin/v9 compile` 一行可以在新建的库里观察解释执行。

```bash
(
  set -eu
  directory=$(mktemp -d)
  trap 'rm -rf "$directory"' EXIT
  store="shm://$directory/library"
  bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
  for source in stdlib/stdio/print.kv stdlib/print.kv stdlib/string/manipulation.kv stdlib/net/endpoint.kv stdlib/net/tcp/stream.kv stdlib/net/http/exchange.kv tutorial/webserver/*.kv; do
    bin/kvlanglayout "$source" "$store" >/dev/null
  done
  bin/v9 compile "$store" /lib/webserver/route --statistics
  bin/kvlang run "$store" /lib/webserver/serve 4
)
```

最后一行打印监听地址和端口。另开终端，把下方的 `PORT` 换成打印出的端口。

```bash
base=http://127.0.0.1:PORT
curl -i "$base/health"
curl -i --data-binary 'hello' "$base/echo"
curl -i "$base/echo"
curl -i "$base/missing"
```

依次得到 `200 ok`、`200 hello`、`405 method not allowed` 和 `404 not found`。用 `make benchmark-web` 比较这份源码的[四路性能](../benchmark/web/)。

### 从原键到响应

- [net](../stdlib/net/endpoint.kv) 提供域名解析、地址查询和关闭操作。[TCP 回显](webserver/tcp_echo.kv)绑定数字地址，端口 0 交给系统分配。[TCP 客户端](webserver/tcp_client.kv)先发送文本，再关闭写方向并读取回显。一次 `net/tcp/read` 至多取 65,536 字节，短读仍可继续，空数组表示对端已结束发送。连接的收发超时以毫秒为单位，设为 0 取消超时。
- [HTTP 客户端](webserver/http_client.kv)调用 `net/http/get(url)`。需要指定方法和请求头时，用 `response/:net/http/Response/ = net/http/call(method, headers, url, body)`。请求头用换行分隔，传输层计算正文长度。默认超时 30 秒。用 `net/http/request` 或 `net/http/callbytes` 的末位参数指定毫秒数，前者收文本，后者收字节。客户端支持 HTTP 和 HTTPS，同一执行内复用连接。3xx 原样返回，4xx 和 5xx 也保留正文。传输失败会中止执行。
- [HTTP 请求头](webserver/http_headers.kv)用 `net/http/receive(server)` 取得独立请求组，按大小写无关的名称查找第一个 `X-Name`。缺失时返回 400。响应组也能调用 `net/http/header(response/headers, name)`。用 `net/http/text(response/body)` 显式解码 UTF-8。
- [路由服务](webserver/http_service.kv)把请求字段直接绑定到当前帧的键，用 `_` 跳过不用的请求头。每次完整请求有独立编号，必须响应一次才可读取下一条。v9 将 `webserver/route`、`net/http/pathmatches`、`string/startswith` 和 `string/eq` 融入 `webserver/_route`。接收和发送各经过一次宿主调用。不同连接可同时传输，KVLang 逐个处理完整请求。
- 服务端采用 libevent 的 HTTP/1.1 明文传输，限制请求头 64 KiB、正文 64 MiB，连接超时 15 秒。服务和连接句柄属于本次执行，不能传给另一个进程。持有句柄时暂停会报 `[active-network]`。先用 `net/close` 关闭，再暂停和恢复。

## 数据库

数据库和表都是组。调用者把 `/db/{dbname}/{tablename}/` 绑定给函数，函数可以在同一数据库内查询，也可以关联两个库的表。下面用一个进程写入，另一个进程查询，金额按分计算。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,stdio/stream/input,string/manipulation,string/index/trie,database/table}.kv tutorial/database/{sales,query}.kv
do
  bin/kvlanglayout "$source" "$store" >/dev/null
done
printf 'price 茶 125\nprice 咖啡 200\norder 咖啡 3\norder 茶 4\ncancel 咖啡 1\n' |
  bin/kvlang call "$store" /lib/sales/load --write=/db/shop/prices/ --write=/db/shop/orders/
bin/kvlang call "$store" /lib/sales/query --read=/db/shop/prices/ --read=/db/shop/orders/
printf '茶\n果汁\n' | bin/kvlang call "$store" /lib/sales/lookup --read=/db/shop/prices/
KVSPACE="$store" bin/kvspace --strict tree /db/shop/
```

预期依次输出 `咖啡 400`、`茶 500`、`茶 125 true` 和 `果汁 0 false`，最后一条命令展示实际的键树。

- [标准库](../stdlib/database/table.kv)的 `database/Int64Table/` 存一列唯一文本键和一列整数值。比如 `prices/index/texts/@int64:0` 存「茶」，`prices/values/@int64:0` 存 125。索引按完整文本分配行号，商品名可以含斜杠。`lookup` 用单独的布尔值区分零价与缺失。
- [写入](database/sales.kv)用 `load` 新建或重置两表，继续写入用 `append`。每行是 `price 商品 单价`、`order 商品 数量` 或 `cancel 商品 数量`。单价非负，数量为正。重复定价、缺少定价、过量撤销和溢出都会停止导入。已经接受的记录保留。这套示例按单写者顺序执行，未提供事务回滚或断电恢复。
- [查询](database/query.kv)先筛出净数量大于零的行，再按商品名做等值内连接，保留首次成交顺序。运行 `python3 -B tutorial/database/test.py`，在解释执行和 v9 编译后分别用独立的 SQLite 聚合查询核对结果。

### SQLite 与 MySQL

[database/sql/mysql](../stdlib/database/sql/mysql/driver.kv) 和 [database/sql/sqlite](../stdlib/database/sql/sqlite/driver.kv) 都用 `execute(database, statement, ...)` 返回受影响的行数，`query(database, statement, ...)` 返回 [database/sql/Result/](../stdlib/database/sql/result.kv)。每次只执行一条预编译语句。问号按位置绑定 `int64`、有限 `float64` 或 `[]char/utf32`，表名和列名写在语句里。每次调用结束即释放连接，跨调用的事务和 SQLite 的内存数据库不适合这个接口。

```kv
result/:database/sql/Result/ = database/sql/sqlite/query(path, "SELECT item, price FROM prices WHERE price >= ?", 100)
if (result/rows > 0) {
    (price:int64, present:bool) = database/sql/integer(result/, 0, database/sql/column(result/, "price"))
    if (present) { println(price) }
}
```

行列均从 0 开始。`database/sql/column` 返回首个同名列号，找不到时返回 -1。`cells/` 以 `[行,列]` 为键，按数据库的文本表示存值，SQL NULL 留空该位置。`database/sql/text` 和 `database/sql/integer` 的第二个写参表示非空值，空串与零均为真。越界访问、整数格式错误、二进制列会报错。

沿用上面已写入价格表的 `store`，把两个数据库接口登记到同一份 KVSpace。

```bash
for source in stdlib/{database/sql/result,database/sql/sqlite/driver,database/sql/mysql/driver}.kv tutorial/database/{sqlite,mysql}.kv
do
  bin/kvlanglayout "$source" "$store" >/dev/null
done
file="$(mktemp -d)/shop.sqlite"
printf '%s\n' "$file" | bin/kvlang call "$store" /lib/sales/export_sqlite --read=/db/shop/prices/
```

[SQLite 导出](database/sqlite.kv)在新文件里建立价格表，逐行绑定商品名和金额，最后打印记录数。[MySQL 导入](database/mysql.kv)从现有表 `prices(item, price)` 读取价格。编译宿主时需安装提供 `mysqlclient` 的开发库。将 `KVLANG_MYSQL_DEFAULTS_FILE` 指向宿主上仅本人可读的 MySQL 客户端配置，连接选项放在 `[client]` 下，用户名和密码无需写进程序或 KVSpace。

```bash
printf 'shop\n' | bin/kvlang call "$store" /lib/sales/import_mysql --write=/db/imported/prices/
bin/kvlang call "$store" /lib/sales/query --read=/db/imported/prices/ --read=/db/shop/orders/
```

运行 `python3 -B tutorial/database/test.py --mysqlserver="$(command -v mysqld)"` 可同时验证三条路径。测试单独初始化临时 MySQL 数据目录，关闭网络，仅使用该目录内的 Unix 套接字。省略该选项时只测 KVSpace 和 SQLite。

## 音视频与信号处理

从仓库根目录加载[采样和滤波](../stdlib/math/signal/processing.kv)、[音频](../stdlib/media/audio/wave.kv)和[视频](../stdlib/media/video/frame.kv)。下面的命令共用一份 KVSpace。

```bash
store="shm://$(mktemp -d)/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,string/manipulation,networld/fs/binary,math/signal/processing,media/audio/wave,media/video/frame}.kv tutorial/media/{audio,video}.kv
do
  bin/kvlanglayout "$source" "$store" >/dev/null
done
bin/v9 compile "$store" /lib/ --rwfunc-only
```

### 处理 WAV

[音频示例](media/audio.kv)读取 16 位有符号整数 PCM。下例先打印采样率、声道数、帧数、时长（纳秒）、峰值和均方根，再用截止频率 750 赫兹、每块 512 帧的一阶低通滤波器处理文件。

```bash
bin/kvlang run "$store" /lib/tutorial/media/levels input.wav
bin/kvlang run "$store" /lib/tutorial/media/audio input.wav 750 512 > filtered.wav
```

`media/audio/Clip/` 的 `samples` 按帧交错存放各声道的 `float64` 值，每个采样值除以 32768。整个文件一次解码，滤波分块执行。`math/signal/lowpass(weight, first, end) -> (samples, history)` 处理左闭右开的帧区间，每个声道在 `history` 中独立保留上次输出。编码时四舍五入并限制到有符号 16 位范围。

### 处理 RGB 视频

[视频示例](media/video.kv)按行读取连续的 RGB24 原始帧。每个像素按红、绿、蓝各一个字节排列，行尾没有填充。下例中每帧为 64 × 48 像素，每次最多读 8 帧。宽高必须与输入一致。

```bash
bin/kvlang run "$store" /lib/tutorial/media/video input.rgb 64 48 8 > mirror.rgb
bin/kvlang run "$store" /lib/tutorial/media/video input.rgb 64 48 8 30000 1001
```

第一条命令逐帧水平镜像。第二条命令指定每秒 30000/1001 帧，逐行输出从 0 开始的帧号、时间戳（纳秒）和按 BT.709 系数计算的平均亮度。时间戳从帧号直接算出，避免逐帧累加舍入误差。v9 可将两个像素循环编译为 CPU 读写码。帧仍存为 `[]uint8`，只在计算亮度时把取到的单个字节显式转为 `int64`。

运行 `python3 -B tutorial/media/test.py` 可用自动生成的输入复核分块边界、声道隔离、时间戳和跨进程恢复。本机有 FFmpeg 时，测试还会核对采样、镜像和 FFV1 无损编码后的每个像素。

## 音乐播放

加载[音乐标准库](../stdlib/music/music.kv)后，在返回 `/device/` 的函数中把一个 `[]uint8` 原键交给 `music/play`。如果音频来自文件，可用已有的文件读写码把完整 WAV 读到这个键。

```kv
path:[]char/utf32 = "soundtrack.wav"
wave:[]uint8 = networld/fs/readbytes(path)
/device/ = music/play(wave)
```

宿主用 SDL 在内存中解码一次，随后异步播放。每个虚拟线程同时播放一条音轨，再次调用 `play` 会从头播放新音轨。暂停用 `/device/ = music/pause()`，从原位置继续用 `/device/ = music/resume()`，提前结束用 `/device/ = music/stop()`。

在主循环中用 `(/device/, active:bool) = music/playing()` 轮询。暂停和结束时 `active` 都是 `false`。线程 8 的状态保存在 `/device/music/@uint64:8/playing` 和 `/device/music/@uint64:8/paused`。自然结束后，下一次轮询会释放设备并把两个键都置为 `false`。主函数退出也会停止播放。播放或暂停期间挂起整个虚拟线程会报 `[active-music]`。

[播放器](device/music.kv)接收一个 WAV 路径。输入 `pause` 暂停，`resume` 继续，`stop` 或输入结束时停止。每次读取命令前打印播放状态。

```bash
store="shm://$(mktemp -d)/player"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,stdio/stream/input,string/manipulation,networld/fs/binary,music/music}.kv tutorial/device/music.kv
do
  bin/kvlanglayout "$source" "$store"
done
bin/kvlang run "$store" /lib/player/listen soundtrack.wav
```

运行 `python3 -B tutorial/device/test.py` 可在无窗口、无扬声器条件下核对播放控制、设备键、首尾采样和错误输入。

## 三维图形与渲染

[三维教程](3d/)从第一个三角形开始。点选[重叠的三角形](https://kvlang.com/zh/tutorial/#/3d/raster/depth.kv)检查每个像素的深度，拖动[三叶结](https://kvlang.com/zh/tutorial/#/3d/trefoil/orbit.kv)观察不同角度的高光。在桌面执行 `bash tutorial/3d/trefoil/view.sh` 体验自由旋转，再进入[三叶结群岛](3d/islands/)。

[骨架示例](3d/animation/skeleton.kv)将同一段动作映射到不同的关节拓扑。[满城星火](3d/choreography/)可从零开始渲染。[星光独舞](3d/starlight/)展示如何把已有动作与镜头、衣料和表情组合成一段影片。

## CPU 入门

在已构建的仓库根目录运行。前一次调用解释执行，后一次调用会使用 v9 能发布的编译产物。两次都应输出 `1`。

```bash
(
  set -e
  directory=$(mktemp -d)
  trap 'rm -rf "$directory"' EXIT
  store="shm://$directory/library"
  bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
  bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
  bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
  bin/kvlanglayout tutorial/cpu/08-leetcode/202_happy_number.kv "$store"
  bin/kvlang run "$store" /lib/test
  bin/v9 compile "$store" /lib/ --rwfunc-only
  bin/kvlang run "$store" /lib/test
)
```

## CUDA

这组按程序是否发射 CUDA 读写码划分。一个程序里可以同时出现 CPU 运算和 CUDA 调用。以 [02 混合执行](cuda/02-mixed.kv) 为例，CPU 先算 `4 × 9`，`cuda/_add` 在 GPU 上加 6，CPU 再减 2 并打印 `40`。

| 示例（按编号升序） | KVSpace 入口 | 张量传输与计算顺序 | 预期输出 |
|---|---|---|---|
| [01 加法](cuda/01-add.kv) | `/lib/tutorial/add` | [`cuda/_add`](cuda/_add.cu) | `42` |
| [02 混合执行](cuda/02-mixed.kv) | `/lib/tutorial/mixed` | [`cuda/_add`](cuda/_add.cu) | `40` |
| [03 四维点积](cuda/03-dot-product.kv) | `/lib/tutorial/dot_product` | 两次 [`cuda/_fill4`](cuda/_fill4.cu) → [`cuda/_dot4`](cuda/_dot4.cu) → [`cuda/_d2h`](../rwkernel/cuda/_d2h.c) | `5.5` |
| [04 二维原位激活](cuda/04-activation.kv) | `/lib/tutorial/activation` | [`cuda/_h2d`](../rwkernel/cuda/_h2d.c) → [`cuda/_relu`](cuda/_relu.cu) → [`cuda/_d2h`](../rwkernel/cuda/_d2h.c) | 依次打印 `0.0` 和 `2.5` |

没有 GPU 时，先按[构建说明](../README_CN.md)准备 KVSpace 及其依赖，构建布局器、执行器和 [`rwkernelcuda`](../tool/publish.c)。下面的检查会读取四个 CUDA 读写码的源码、时间和参数，核对四个程序的入口和输出断言是否存在，不会编译或执行 CUDA。

```bash
make rwkernelcuda KVSPACE_SRC="$KVSPACE_SRC"
python3 -B tutorial/cuda/test.py --layout-only
```

实际执行需要 Linux、支持目标 GPU 的 CUDA Toolkit 12.8 或更新版本、可用的 `nvcc`，以及支持 `cuKernelGetParamCount` 的 NVIDIA 驱动。RTX 2060 可使用 CUDA 12.8。本地联调时，`KVSPACE_SRC` 和 `DEEPX_HEAP_CUDA_SOURCE` 分别指向提供 `kvspaceServeResourceExtension` 和 `deepxCudaRelease` 的源码目录。以下命令先运行[发射器测试](../runtimec3/rwkernellaunch/tests/cuda.cu)，再逐行核对四例的输出。

```bash
make test-cuda KVSPACE_SRC="$KVSPACE_SRC" DEEPX_HEAP_CUDA_SOURCE="$DEEPX_HEAP_CUDA_SOURCE"
```

### 直接发布 CUDA 读写码

在仓库根目录运行以下命令。`rwkernellayout` 登记 C 和 CUDA 源文件，`kvlanglayout` 布局 `.kv` 程序。[`rwkernelcuda`](../tool/publish.c) 从 KVSpace 的 `.src/gpu/nvidia/cuda/` 读取 CUDA 源码，按 `.param/` 的参数顺序整理签名，委托 `nvcc --cubin` 编译。一次发布可指定多个读写码，按给出的顺序逐项验证和写入。示例最后一行应输出 `40`。

```bash
make rwkernelcuda KVLANG_CUDA=ON KVSPACE_SRC="$KVSPACE_SRC" DEEPX_HEAP_CUDA_SOURCE="$DEEPX_HEAP_CUDA_SOURCE"
directory=$(mktemp -d)
store="shm://$directory/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/stdio/print.kv "$store" >/dev/null
bin/kvlanglayout stdlib/print.kv "$store" >/dev/null
bin/rwkernellayout "$store" nvcc tutorial/cuda/_*.cu
for source in tutorial/cuda/*.kv
do
  bin/kvlanglayout "$source" "$store"
done
bin/rwkernelcuda publish "$store" /lib/cuda/_add /lib/cuda/_fill4 /lib/cuda/_dot4 /lib/cuda/_relu
bin/kvlang run "$store" /lib/tutorial/mixed
```

在 RTX 2060 上，发布工具核对设备入口、参数布局和发射尺寸，确认源码时间仍有效，将二进制存入 `/lib/cuda/_add/gpu/sm_75`，最后把 `gpu/nvidia/sm_75` 写入 `/lib/cuda/_add/.isa`。执行时 [runtimec3](../runtimec3/rwkernellaunch/gpu/cuda.c) 从 KVSpace 装载并调用 `cudaLaunchKernel`。v9 只负责 CPU 融合。

- `bin/rwkernelcuda check "$store" /lib/cuda/_dot4` 只检查登记的声明、实现类型和源码是否齐全。无需 GPU 或 `nvcc`。
- 编译需要外部头文件时，在第一条路径前加 `-I/绝对目录`，可重复指定。
- 从普通函数生成 CUDA 源码时，生成器应在读取每个函数时记下 `‥ctime`。在头文件选项之后、第一条读写码路径之前，为每个依赖传入 `--depends=/lib/函数名@时间值`。同批产物共用这份依赖清单。`check` 验证依赖，`publish` 在编译前后核对并写入产物。已装载的入口在调用时也会验证这些时间。
- 对含数组的读写码，可在对应路径后加 `--launch=1,2,1,1,2,1,16`。七个数依次为网格三维、线程块三维和每块共享内存字节数。省略时由执行器按输出元素数计算。
- [测试程序](cuda/test.py) 使用同一发布工具，额外验证发布失败、旧产物失效、显存释放和跨进程恢复。

### CUDA 怎样读写张量

一个张量绑定一个键，`langtype` 保存形状和元素类型。CPU 数组的 xvalue body 连续存放元素。显存数组使用 `KVSPACE_STORAGE_DEVICE_MEMORY`，body 保存 [deepx-heap-cuda](https://github.com/array2d/deepx-heap-cuda) 的 96 字节分配描述符。每个执行进程独立映射这块显存，键中没有进程指针。

```kv
def cuda/_fill4(R float64 #first, R float64 #second, R float64 #third, R float64 #fourth) -> (W [4]float64 #values) on gpu/nvidia
def cuda/_dot4(R [4]float64 #left, R [4]float64 #right) -> (W [1]float64 #product) on gpu/nvidia
def cuda/_relu() -> (RW [+]float64 #values) on gpu/nvidia
```

[点积](cuda/03-dot-product.kv)将四个标量作为启动参数传给 `cuda/_fill4`，由 GPU 在显存中初始化向量。点积直接使用这两个显存键。直到 `result:[1]float64 = cuda/_d2h(product)` 才把 8 字节结果复制到 CPU。CPU 可以读取 `result[0]`，直接读取 `product[0]` 会报错。

[激活](cuda/04-activation.kv)从已有 CPU 矩阵出发。`values:[+]float64 = cuda/_h2d(input)` 将矩阵复制到独立的显存键，具体形状沿用 `[2,2]float64`。`values = cuda/_relu()` 原位更新显存，`input` 保持原值。`result:[2,2]float64 = cuda/_d2h(values)` 复制回新的 CPU 键。两次复制各 32 字节。两个方向都要求类型和形状匹配。

手写 CUDA 实现时，按 `.param/` 先读后写排列形参，两侧都从离零最近的参数位开始。含数组的调用遵循以下规则。

- 每个数组占一个设备指针。定形数组的尺寸已在声明中给出。`[]T` 和 `[+]T` 的指针后另传一个 `uint64_t` 元素总数。设备端按连续元素访问，完整形状仍保存在 KVSpace。
- 读参和 `RW` 写参必须已在显存。新写参直接在显存分配，具体形状由声明或调用者的写槽给出。`cuda/_relu` 通过同一写参数位读写原键，复用设备地址。
- 标量读参按 64 位槽值传入，标量写参传设备指针。纯标量读写码使用 `(reads, writes, rows)` 批量接口。
- 默认每个线程块有 128 个线程，以最长写参的元素数确定线程块数。标量写参计一个元素，所有输出均为空时无需发射。CUDA 代码应检查线程索引。
- 处理数组的读写码也可以由编译器明确指定发射参数。二进制 xvalue 的属性 14 依次保存网格的 x、y、z，线程块的 x、y、z，以及每块动态共享内存字节数，共 7 个小端 `uint32`。维度必须大于零，超出设备上限会拒绝装载。
- CUDA 读写码在独立 `.cu` 文件首行的签名末尾声明 `on gpu/nvidia`。`rwkernellayout` 把原文写入 `.src/gpu/nvidia/cuda/`，`rwkernelcuda` 从 KVSpace 读取源码并调用 nvcc。

### 跨进程恢复显存张量

同一台 Linux 机器、同一用户和同一块 GPU 上，一个 KVSpace 由一个显式启动的 [holder](../rwkernel/cuda/device_memory.c) 持有显存分配。只有标量的例子可独立运行。测试程序为测试启动临时 holder，退出时关闭。手动执行时，先按上面的发布示例生成 KVSpace，再在终端一运行以下命令。

```bash
bin/kvlang holder "$store"
```

终端二将 `store` 设为终端一打印的 `holder ready` 后面的地址。第一条命令在两次显存初始化后退出。从标准错误的 `paused vid=N` 取出数字，后续两次调用沿用这个编号。

```bash
bin/kvlang run "$store" --pauseafterinstructions=2 /lib/tutorial/dot_product
read -r vid
bin/kvlang holder "$store" --check "/vthread/@uint64:$vid/@uint32:1/left" "/vthread/@uint64:$vid/@uint32:1/right"
bin/kvlang resume "$store" "$vid" --pauseafterinstructions=1
bin/kvlang resume "$store" "$vid"
```

`holder --check` 让正在运行的 holder 逐个核对原键的分配标识与描述符。全部仍由它持有时返回 0，遇到第一个失效的键就报告路径并返回 1。查询不映射显存，也不复制张量。重启 holder 后，旧分配的描述符即使还在 KVSpace 里也无法通过检查。

第一次 `resume` 在原显存上计算点积。第二次 `resume` 执行显式 `cuda/_d2h`，打印 `5.5`。`--pauseafterinstructions=N` 逐条解释 N 条指令，分配和映射请求不计步。同一 `vid` 同时只允许一个执行进程。暂停时进程关闭本地映射，KVSpace 的虚拟线程保留栈，`‥pc` 指向下一条指令，`‥status` 变为 `paused`。

KVSpace 用受管键保存显存描述符，形状仍在 `langtype`。检查受管键用 `kvspaceReadResource` 读取快照。子函数返回时，写到调用方原键的张量继续有效。命令执行完毕后释放虚拟线程栈上的显存，保留普通键。其它进程也可以直接删键、删树。删除前必须关闭所有映射。仍有映射时立即返回 `-EBUSY`，该键保持绑定。holder 关闭导出描述符并通过 `cuMemRelease` 归还最后一个分配句柄后，KVSpace 才提交删除。树操作按键提交，遇错停止。

使用 `bin/kvlang holder "$store" --statistics` 可在退出时查看分配次数、同步释放次数，以及同时发布的张量有效字节与分配容量各自的峰值。容量按显卡的分配粒度向上取整，不含驱动上下文和其他进程的开销。统计只写到终端。

### 让多次预测共用权重和中间张量

保持终端一的 holder 运行。在终端二用同一个 `store` 执行 [03-dot-product.kv](cuda/03-dot-product.kv) 中的函数。

```bash
bin/kvlang call "$store" /lib/tutorial/initialize_weights --write=/weights
bin/kvlang call "$store" /lib/tutorial/predict --read=/weights --write=/output
bin/kvlang call "$store" /lib/tutorial/print_predictions --read=/output
bin/kvlang call "$store" /lib/tutorial/activate_weights --write=/weights
bin/kvlang call "$store" /lib/tutorial/predict --read=/weights --write=/output
bin/kvlang call "$store" /lib/tutorial/print_predictions --read=/output
```

第一次输出 `-3.0 -2.0`。原地激活权重后输出 `3.0 4.0`。权重由调用方持有，跨进程复用。`predict` 在自己的栈上声明 `state/`，两次调用 `project` 都向其中的 `input`、`score` 原键写入。两次返回只复制各自的 8 字节点积结果到 CPU。`predict` 结束时释放这组中间张量，保留外部的 `/weights` 与 `/output`。

决定放弃已暂停的计算时，运行 `bin/kvlang discard "$store" "$vid"`。该操作会删除线程栈，释放栈上的显存张量。调用方传入的原键保留，已发生的写入不会回滚。暂停提示只在交出执行权后输出。进程异常中断不会自动生成可恢复的暂停点。

### 同一进程连续接管请求

在终端二执行下面的例子。每次用 `--pauseafterinstructions=0` 建立独立的虚拟线程，交给同一个常驻进程计算。两次都应输出 `5.5`。

```bash
python3 -B - "$store" <<'PY'
import subprocess
import sys
from tutorial.cuda.test import execute, execution_channel, runner

store = sys.argv[1]
with execution_channel(store) as submit:
    for _ in range(2):
        identifier = execute(store, "/lib/tutorial/dot_product", 0)
        try:
            print("".join(submit(identifier)), end="")
        finally:
            subprocess.run([runner, "discard", store, identifier], check=True)
PY
```

宿主用一对本地套接字连接 `bin/kvlang resume "$store" --channel=<描述符>`。一次提交一个十进制线程号和换行，收到 `线程号 状态码` 后再提交下一次。程序输出单独走标准输出。流式生成时，宿主可发送 `-线程号` 和换行请求取消。执行进程在下一次宿主调用前停止并返回 `-ECANCELED`。已结束的线程保留原结果，迟到的取消不影响下一次请求。

所有需要恢复的任务完成后，在终端一按 Ctrl+C 结束 holder。结束前先释放所有显存键。holder 提前退出会使原端点失效，后续删除无法确认物理归还，直接报错。新进程不能接管旧端点。

新增示例时，测试程序会把文件名去掉编号，并把连字符换成下划线。例如 `03-dot-product.kv` 对应 `lib tutorial/` 中的 `def dot_product() -> ()`。文件头的 `// 期望输出` 按逗号分隔各行。读写码的文件名、声明末段和 CUDA 导出符号要一致，例如 `_dot4.cu`、`cuda/_dot4` 和 `_dot4`。

## CPU 示例索引

按主题查找示例，统一用 `bin/kvlang run` 执行。表中按学习顺序分组，组内按原编号升序排列。文件数包含反例和多文件程序的各个部分。

| 学习主题 | 目录 | 文件数 | 重点 |
|---|---|---:|---|
| 程序基础 | [01 基础](cpu/01-basics/) | 13 | 变量、数值、布尔值与输出 |
| 程序基础 | [02 函数](cpu/02-func/) | 7 | 读写参、嵌套调用、递归 |
| 程序基础 | [03 控制流](cpu/03-control/) | 6 | 分支、循环和退出条件 |
| 程序基础 | [07 库](cpu/07-lib/) | 12 | 命名空间、跨文件调用 |
| 数据与寻址 | [04 数组](cpu/04-ndarray/) | 8 | 连续数组、形状、切片与类型重解释 |
| 数据与寻址 | [05 字典](cpu/05-dict/) | 15 | 静态成员、动态键、稀疏追加与坐标 |
| 数据与寻址 | [10 类型](cpu/10-types/) | 9 | 类型约束、指针、参数绑定 |
| 数据与寻址 | [11 字符串](cpu/11-string/) | 9 | 编码、字符、拼接和格式化 |
| 数据与寻址 | [12 结构体](cpu/12-struct/) | 5 | 组、字段和原键写入 |
| 算法 | [06 经典算法](cpu/06-algo/) | 8 | 最大公约数、递归、统计 |
| LeetCode | [08 题解](cpu/08-leetcode/) | 88 | 84 个题号，含 4 道题的第二种解法 |
| 标准库与宿主 | [13 标准库](cpu/13-stdlib/) | 31 | 需要先登记对应的库 |
| 标准库与宿主 | [14 外部交互](cpu/14-networld/) | 12 | 进程、文件与目录 |
| 调试与执行 | [09 调试](cpu/09-debugger/) | 3 | 断点、调用栈 |
| 调试与执行 | [15 虚拟线程](cpu/15-vthread/) | 5 | 创建、执行与恢复 |
| 回归验证 | [16 历史语料](cpu/16-runtimec-corpus/) | 40 | 语义边界、预期错误和已知限制 |

## ndarray 与 map

| 表达式 | 存储与寻址 | 例子 |
|---|---|---|
| `a[i]` | 在同一 xvalue 的连续数据区内索引元素 | [初始化](cpu/04-ndarray/fill_init.kv) |
| `m/0` | 位置型 map 的整数键，末段类型为 int64 | [位置索引](cpu/05-dict/map_coord.kv) |
| `m/[1,2]` | 一个定长同型数组段，长度、元素类型和各元素的位模式共同决定键的身份 | [数组键](cpu/10-types/05-array-key.kv) |
| `m/{key}` | 从变量取得一个类型与 map 声明匹配的路径段 | [取回坐标](cpu/16-runtimec-corpus/member/coordinate_key.kv) |

ndarray 直接在目标键上分配一个 xvalue，`ndarray/_fill` 写入元素。`[+]int64` 允许维数变化。[原地变形示例](cpu/13-stdlib/ndarray/ops.kv) 将 4 个元素变成 2 × 2，再展平。变形只改属性区中的形状，元素总数、数据和键都保持不变。

[同名键示例](cpu/16-runtimec-corpus/array/ndarray_vs_map.kv) 同时使用 `data[1]` 和 `data/1`。`map` 是原生类型。加载 [顶层函数](../stdlib/map.kv) 后，`from_ndarray` 可以按下标建立独立成员。[稀疏追加](cpu/05-dict/array_append_sparse.kv) 中，`append` 通过 `map/_nextindex` 取得最大非负整数键的下一个位置，保留中间的空位。没有非负键时从 0 开始。最大键已达 int64 上限时追加失败，已有成员保持不变。

## CPU 回归

先按[构建说明](../README_CN.md)准备 KVSpace v0.3.48、kvlanglayout、rwkernellayout、runtimec3 和 v9。在仓库根目录执行以下命令。省略 `--v9-bin` 只跑解释执行。加上该参数后，对通过输出检查的程序另外建立独立的 KVSpace，运行 v9 后逐行核对相同的期望输出。v9 可以保留部分解释执行。

```bash
python3 -B tutorial/test.py --kvspace=shm:///tmp/kvlang-tutorial --filter=08-leetcode/ --v9-bin=bin/v9
python3 -B tutorial/test.py --kvspace=shm:///tmp/kvlang-tutorial --filter=14-networld/ --v9-bin=bin/v9
```

去掉 `--filter` 即可运行 `cpu/` 下的全部正式用例。测试器将传入地址用作临时目录前缀。程序在各自的目录中运行，完成后清理。文件和进程例子会执行本机命令。计时行 `__bench_ns:` 与 `__bench_us:` 单独解析，普通输出按行比较，类型反例须命中指定的错误。

[单文件](cpu/07-lib/single/lib.kv)、[跨库调用](cpu/07-lib/cross/lib_b.kv)和[同库多文件程序](cpu/07-lib/multi/lib_b.kv)都只输出一行 `7`。后两个例子先加载各自的 `lib_a.kv`。持续集成逐个执行这三个入口，并检查各自的输出断言和 v9 核对次数。

标准库依赖见[测试器](test.py)的 `LIBRARIES`。例如 `networld/edit` 依次依赖 `string`、`path` 和 `networld/fs`。[crashrecover.sh](cpu/15-vthread/crashrecover.sh) 用 `SIGKILL` 终止自己启动的进程。第 3 步后的两帧仍可读取。执行器未交还执行权，当前 `resume` 会返回 `vthread-busy`。

[创建虚拟线程](cpu/15-vthread/03-create-run.kv) 和 [嵌套运行](cpu/15-vthread/06-nested-run.kv) 用 `kvlang run "$store" --pauseafterinstructions=0 /lib/child` 这样的命令 在第一条指令前暂停，按返回的线程号调用 `kvlang resume`。[休眠](cpu/15-vthread/04-sleep.kv) 通过宿主执行 `sleep`，同时检查退出码与实际经过的时间。

[重建函数](cpu/13-stdlib/kvlang/02-printlib.kv) 需要通过测试器运行。测试器用 `KVLANG_TUTORIAL_KVSPACE` 指定本例的临时库。示例检查 `/lib/pl_probe/add/.src` 从存在到删除的变化，再对比两次 `kvlang/_printlib` 的结果。

## CPU 迁移历史

在 [86002b4b](https://github.com/array2d/kvlang/commit/86002b4bb0c9240dc2f0468f97890238766db479) 中，298 份教程有 136 份不能在空库布局。复测版本为 `869ba4ad`。这 136 份中，79 份现在能在空库布局，5 份要先登记读写码，33 份还需要标准库，17 份仍不能单独布局。另 2 份依赖已移除的外部句柄，已删除。

下表对比两版共有的 296 份文件，逐文件新建独立的 KVSpace。各版按表中顺序加载本版提供的读写码和标准库。

| 布局输入 | 基线通过 | 复测通过 | 新增通过 | 回退 |
|---|---:|---:|---:|---:|
| 空库 | 162 | 241 | 79 | 0 |
| 登记读写码，85 个增至 100 个 | 149 | 241 | 92 | 0 |
| 再加载标准库，6 份增至 12 份 | 156 | 274 | 118 | 0 |

前两行通过数相同，文件不同。真实签名使 5 份进程调用可以布局，也暴露了 5 份数值类型错误。加载标准库后仍有 22 份不能单独布局，其中 16 份有待解决的问题，3 份是预期拒绝的反例，2 份需要同目录的依赖，1 份只有说明。

以下命令统计 `cpu/` 中各函数的崩溃恢复判定。每个文件独立布局，只登记 `rwkernel/` 下的 C 读写码签名并依次加载 `stdlib/stdio/print.kv` 和 `stdlib/print.kv`。`layout_failed` 包含缺少其他库依赖的文件和预期拒绝的反例。完整依赖下的执行结果见下一节。

```bash
DYLD_LIBRARY_PATH="$PWD/lib" LD_LIBRARY_PATH="$PWD/lib" \
  cargo test --locked --manifest-path kvlanglayout/Cargo.toml --test crash_resume_corpus -- --ignored --nocapture crash_resume_corpus verbose
```

## CPU 执行结果

[解引用](cpu/10-types/09-deref.kv) 用 `vthread/_abskey(x)` 取得栈上原键的指针。`println(vthread/_vid(), vthread/_stackid(), vthread/_stackkey())` 可直接打印线程号、帧号和当前帧的目录。当前线程的栈可用 `kvlang/_printstack(vthread/_vid())` 读取。

CPU 测试覆盖 `cpu/` 下的 271 份文件。按实际依赖运行，先核对解释执行，再用 v9 核对同一份断言。

| 检查范围 | 通过 | 失败 | 未单独执行 |
|---|---:|---:|---:|
| 解释执行和预期诊断 | 266 | 0 | 5 |
| 增加 v9 核对 | 266 | 0 | 5 |

266 项通过中，263 项通过两路输出核对，3 项验证预期诊断。未单独执行的有 2 份库依赖和 3 份手动调试程序。LeetCode 88 份、数组 8 份和文件及进程交互 12 份均通过两路核对。

[除零后的栈](cpu/15-vthread/05-printstack.kv) 在两路中均保留两帧、原参数和当前指令。

## 待修复用例

[pending/](pending/) 沿用原分组、文件名、依赖和输出断言。加 `--pending` 只运行这个目录，仍可用 `--filter` 选择单个分组或文件。测试失败时返回非零状态。每次运行的失败清单写入 `tutorial/test_failures.csv`。

```bash
python3 -B tutorial/test.py --pending --kvspace=shm:///tmp/kvlang-tutorial --v9-bin=bin/v9
python3 -B tutorial/test.py --pending --kvspace=shm:///tmp/kvlang-tutorial --filter=12-struct/
```

迁入时的 21 份用例中，13 份在布局时被拒绝，8 份在解释执行时失败。下表按失败项数降序排列。

| 待解决的问题 | 项数 | 代表例子 |
|---|---:|---|
| 指针复制、判空及结构体中的可变指针 | 10 | [链表](pending/12-struct/03-linked-list.kv)、[空指针](pending/16-runtimec-corpus/pointer/pointer_none.kv) |
| 定宽数值转换、运算与浮点输出 | 5 | [窄类型](pending/01-basics/type_narrowing.kv)、[单精度输出](pending/16-runtimec-corpus/operators/float32_print.kv) |
| 同线程动态调用与程序内断点 | 2 | [动态调用](pending/15-vthread/01-call.kv)、[暂停](pending/09-debugger/pauses.kv) |
| 无符号格式化、数字解析和按码点替换字符 | 2 | [数字转换](pending/11-string/08-strconv.kv)、[替换字符](pending/16-runtimec-corpus/string/char_utf32_set.kv) |
| 未初始化局部键的读取规则 | 1 | [先读后写](pending/01-basics/none.kv) |
| 随机数生成与无符号范围检查 | 1 | [随机数](pending/01-basics/random.kv) |

## 发布教程预览

站点构建会递归收录本目录下的每份 `.kv`。在 [site/public/tutorial/](../site/public/tutorial/) 下按相对路径放置同名的 `.txt` 终端记录、图片或 `.mp4`。例如，`3d/raster/depth.png` 对应 `3d/raster/depth.kv`，`3d/islands.mp4` 对应整个 `3d/islands/`，同名图片作为影片封面。文件对应的素材优先于共享素材。

同名 `.json` 可以指定中英文标题、说明和所在目录的入口文件。影片的镜头用从零开始的帧号标记，按时间升序排列。进入 `site/` 运行 `npm run build` 可核对素材归属、入口与镜头顺序。
