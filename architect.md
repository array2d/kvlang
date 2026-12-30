# architect

设计者：miaobyte
规则制定级别：最高
设计日期：2026/11/12

## 1. kvspace 依赖组件

- blockmalloc — https://github.com/array2d/blockmalloc
- slotsboxmalloc — https://github.com/array2d/slotsboxmalloc

## 2. kvlangxvalue 依赖

- kvspace — https://github.com/array2d/kvspace

## 3. kvlang/kvlanglayout 依赖

- kvspace — https://github.com/array2d/kvspace
- kvlangxvalue — https://github.com/array2d/kvlangxvalue

kvlang/rwkernellayout 复用 kvlang/kvlanglayout 的签名文法与参数存储，独立登记外语实现。

## 4. kvlang/runtimec3 依赖

- kvspace — https://github.com/array2d/kvspace
- kvlangxvalue — https://github.com/array2d/kvlangxvalue
runtimec3 统一向目标架构发射所有 rwkernel。执行状态保存在 KVSpace 中。

## 5. kvlang/rwkernel 宿主依赖

- json-c
- kvlang/kvlanglayout
- kvlang/runtimec3
- kvlangxvalue
- kvspace
- libcurl
- readline

## 6. v9 依赖

- kvspace — https://github.com/array2d/kvspace
- kvlangxvalue — https://github.com/array2d/kvlangxvalue
