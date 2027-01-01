# 控制台与命令行脚本

八个普通函数共用一个 KVSpace。先把程序装入库，再用不同的参数和输入运行。需要已经[构建好的命令行工具](../../README_CN.md#开始使用)和 Bash，不需要显卡。

## 装入程序

在仓库根目录执行。下面的命令都在同一个终端里运行。

```bash
directory=$(mktemp -d)
store="shm://$directory/library"
bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/print.kv stdlib/string.kv tutorial/console/*.kv
do
    bin/kvlanglayout "$source" "$store" >/dev/null
done
```

`run` 把入口名称之后的文字逐个传给程序，包括空串、`--` 和以减号开头的内容。读参 `*'[int64]'[]char/utf32 #arguments` 按从 0 开始的整数键取值。入口路径不占位置。程序正常结束时，写参 `*uint8 #exitcode` 决定进程退出码。

## 串联两个进程

[过滤](filter.kv)逐行保留包含指定文本的记录。[编号](number_lines.kv)给收到的每一行加上序号。下面只给过滤器一个参数，开头的 `--` 和末尾的空格都属于匹配文本。

```bash
printf '跳过\n\n--中文 一\n跳过\n--中文 二' |
    bin/kvlang run "$store" /lib/console/filter '--中文 ' |
    bin/kvlang run "$store" /lib/console/number_lines
printf '退出码 %s\n' "${PIPESTATUS[*]}"
```

```text
1 --中文 一
2 --中文 二
退出码 0 0 0
```

把两个程序交换位置，结果里的行号会变成 3 和 5。把匹配文本换成 `不存在`，两个程序都没有输出，三个进程依次返回 `0 1 0`。省略过滤参数时，过滤器向标准错误写入 `usage: filter TEXT` 并返回 2。空字符串是有效参数，会匹配所有行。

`stdio/_readline()` 返回一行文本和一个布尔值。空行是 `("", true)`，输入结束是 `("", false)`。读取时去掉行末的换行符或回车换行符，最后一行没有换行符也照常处理。`println` 补上换行符并刷新输出，下游收到一行就能开始处理。

## 只保留末尾几行

[tail](tail.kv) 默认输出最后 10 行。用 `--lines=2` 或 `--lines 2` 指定行数。下面先给原始输入编号，最后保留空行和没有换行符的末行。

```bash
printf '第一行\n第二行\n\n末行' |
    bin/kvlang run "$store" /lib/console/number_lines |
    bin/kvlang run "$store" /lib/console/tail --lines=2
```

输出的第 3 行只有编号与分隔空格，第 4 行是 `4 末行`。脚本循环使用整数键，最多保留指定行数。行数为 0 时立即退出，负数、带符号或溢出的参数返回 2。

## 按首次出现顺序统计词频

[word_frequency](word_frequency.kv) 用 `string/fields` 按 Unicode 空白分词，保留标点并区分大小写。

```bash
printf '春天　a/b 春天\n/ a/b 春' |
    bin/kvlang run "$store" /lib/console/word_frequency
```

```text
2 春天
2 a/b
1 /
1 春
```

`for (character in word)` 每次取得一个 `char/utf32`。脚本用 `[前缀编号, 码点]` 作二元定长数组键，沿字典树找出整个词的编号。这样 `春` 和 `春天` 共享前缀，各自计数。词里的 `/` 和零字节也只作为码点参与查找。

## 原样拼接二进制流

[copy_bytes](copy_bytes.kv) 按参数顺序读取普通文件。`-` 代表标准输入，省略参数时也从标准输入读。下例将管道里的两个字节夹在两个文件之间。

```bash
printf A > "$directory/first"
printf B > "$directory/last"
printf '\000\377' |
    bin/kvlang run "$store" /lib/console/copy_bytes "$directory/first" - "$directory/last" |
    od -An -tx1
```

输出的十六进制字节为 `41 00 ff 42`。`print(data)` 原样写出 `[]uint8`，不转码、不加换行。

```kv
def stdio/_readbytes(R int64 #limit) -> (W []uint8 #data)
```

`limit` 必须为正。一次最多读取 `limit` 字节，当前宿主单次上限为 65,536 字节。短读后继续读，只有空数组表示输入结束。读取错误会终止执行。文件不存在或路径是目录时，脚本向标准错误报告路径，继续处理后续参数，最终返回 1。

## 从终端或管道登记团餐

[登记团餐](interactive.kv)接受餐名和份数。手动执行 `bin/kvlang run "$store" /lib/console/登记团餐` 即可输入。空行查询小计，行首按 Ctrl+D 结束，订满 100 份也会结束。

```bash
printf '牛肉面　2\n\n茶 0\n汤 5' |
    bin/kvlang run "$store" /lib/console/登记团餐 2>"$directory/messages"
```

标准输出只包含成功的登记和合计。

```text
牛肉面 2 份
汤 5 份
合计 7 份
```

`cat "$directory/messages"` 可以看到小计和错误提示。

```text
已登记 2 份
份数须为 1 到 98 之间的整数
```

- `stdio/_isterminal(0)` 判断标准输入是不是终端。传 1 或 2 分别检查标准输出或标准错误。提示由 KVLang 写到标准错误，管道输入时不显示提示。三个描述符须保持打开，不需要的输入可从 `/dev/null` 重定向。
- `string/fields` 按 Unicode 空白分词，包括普通空格、制表符和全角空格。餐名本身不能包含空白。
- `(份数:int64, 有效:bool) = string/parseint64(字段/1, 10)` 要求完整的整数文本，支持 2 到 36 进制、可选正负号和大小写字母。格式错误、溢出或进制越界返回 `(0, false)`。合法的 `0` 返回 `(0, true)`，餐厅再按剩余供应量决定能否接单。

## 按参数顺序检查文件

[文件报告](file_report.kv)处理完所有路径再返回。它跟随符号链接，普通文件按字节计数，目录、设备文件和不存在的路径都报错。下例故意在两个普通文件之间放入一个缺失路径。

```bash
: > "$directory/empty"
printf abc > "$directory/a b"
bin/kvlang run "$store" /lib/console/file_report "$directory/empty" "$directory/missing" "$directory/a b"
printf '退出码 %s\n' "$?"
```

标准输出按顺序列出两个文件及其大小 0 和 3。标准错误包含缺失路径，程序退出码为 1。

## 运行外部命令

[运行命令](run_command.kv)把收到的整组参数直接传给 `networld/proc/_exec`。第一个参数是可执行文件名。空环境组表示继承当前环境，两个未绑定的可选写参让子进程直接使用当前标准输出和标准错误。

```bash
bin/kvlang run "$store" /lib/console/run_command printf '<%s>\n' 'two words' '$HOME'
```

```text
<two words>
<$HOME>
```

`$HOME` 原样输出，程序不会把收到的文字再拼成一条 shell 命令。子进程退出码原样返回，启动失败返回 127。只运行自己信任的命令。

## 编译、验证和清理

```bash
bin/v9 compile "$store" /lib/ --rwfunc-only
printf '米饭 3\n' | bin/kvlang run "$store" /lib/console/登记团餐
python3 -B tutorial/console/test.py
rm -rf "$directory"
```

`v9` 能将 `string/contains` 和 `string/parseint64` 编译为 CPU 机器码，也能编译 `string/fields` 中的部分循环。八个入口仍由解释器调度，标准流、文件和子进程操作由宿主执行。[测试](test.py)使用独立的临时库，分别在解释执行和启用 v9 后逐字节比较两个输出通道与退出码，验证读完一行或一段字节后暂停，再由另一个进程继续读取同一条管道。

恢复保留程序已有的参数和计算结果，标准流由恢复进程提供。如果程序刚检查过终端就暂停，此时换用管道恢复，已得到的判断结果仍有效，标准错误可能出现一次提示。下一次读取会重新检查。
