# kvlang 统一构建：各自包含在 repo 内（可执行 bin/，库 lib/，后端 lib/kvspace/），
# 不装 /usr；各组件独立编译。
#   make runtimec2  旧 c2 runtime（已归档 oldhero/runtimec2，非默认）
#   make oldhero    Go 旧 runtime（kvlang-go，兼容保留，即将归档）
#   make test       全量 tutorial 回归
#   make json       Go json 扩展（json-rwkernelext；待 TASK-042 升级，当前构建不出）
#   make clean      清理 bin/ 与各构建目录
#   make clear      install 的逆操作：删系统目录里 kvspace/kvlang 的 .so 与可执行
#   make status     列出系统目录里已安装的库 / 可执行 / 头
# kvspace 后端由 libkvspace dispatch 前端按 DSN 运行时选择，不再编译期切换。

# 两级布局（repo 即 prefix）：可执行 → bin/，库 → lib/（后端在 lib/kvspace/）。
BIN         := bin
LIB         := lib
BACKEND     := lib/kvspace
# 产物后缀：Linux=.so macOS=.dylib（uname 判 Darwin，跨平台确定）。
# C2_LIB 已随 runtimec2 归档一并删除：它只用于取 c2 产物名，
# 现在 c2 不进默认构建，留着就是一条指向已归档物的死引用。
ifeq ($(shell uname -s),Darwin)
SHARED_LIBRARY_SUFFIX := dylib
else
SHARED_LIBRARY_SUFFIX := so
endif

.PHONY: all runtimec3 runtimec2 kvlanglayout rwkernellayout json oldhero test clean \
        status clear clear-headers clear-all \
        kvspace-libs kvlang-xvalue check-kvspace-head stale-gate

all: stale-gate kvlanglayout rwkernellayout runtimec3 rwkernelcuda

.PHONY: vscode-extension
VSCODE_EXTENSION_DIRECTORY ?= $(CURDIR)/build
vscode-extension:
	@set -eu; \
	tag=$$(git describe --tags --abbrev=0 --match 'v[0-9]*'); \
	printf '%s\n' "$$tag" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$$'; \
	version=$${tag#v}; \
	mkdir -p "$(abspath $(VSCODE_EXTENSION_DIRECTORY))"; \
	cd extensions/kvlang; \
	npx --yes --package=@vscode/vsce@4.1.1 vsce package "$$version" \
		--no-update-package-json --no-git-tag-version --no-dependencies \
		--out "$(abspath $(VSCODE_EXTENSION_DIRECTORY))/kvlang-$$version.vsix"

test: all kvspace-cli
	python3 -B tutorial/console/test.py
	python3 -B tutorial/device/test.py
	python3 -B tutorial/webserver/test.py
	python3 -B tutorial/3d/test.py
	python3 tutorial/test.py --no-build --kvspace=shm:///tmp/kvlang-test.shm

.PHONY: play-knot-isles
play-knot-isles: runtimec3
	bash tutorial/3d/islands/play.sh

.PHONY: test-cuda
test-cuda: KVLANG_CUDA = ON
test-cuda: rwkernelcuda
	cmake --build build/runtimec3 --target test_cuda -j
	ctest --test-dir build/runtimec3 --output-on-failure -R '^cuda$$'
	python3 -B tutorial/cuda/test.py
	python3 -B tutorial/3d/test.py --cuda

build/benchmark-web/ready: benchmark/web/prepare_lua.sh
	@bash $< >&2
	@touch $@

.PHONY: benchmark-web
benchmark-web: build/benchmark-web/ready
	@python3 -B -u benchmark/web/run.py $(BENCHMARK_OPTIONS)

.PHONY: benchmark
benchmark:
	@python3 -B -u benchmark/run.py $(if $(BENCHMARK_DIRECTORY),--prepare "$(BENCHMARK_DIRECTORY)") $(BENCHMARK_OPTIONS)

.PHONY: v9
v9: kvlanglayout rwkernellayout
	cmake -S v9 -B build/v9 -DCMAKE_BUILD_TYPE=Release \
	  -DKVSPACE_INCLUDE_DIRECTORY="$(KVSPACE_INCLUDE_DIRECTORY)"
	cmake --build build/v9 --target v9 -j
	cmake --install build/v9 --prefix "$(CURDIR)" --component Runtime

KVLANG_CUDA ?= OFF
.PHONY: rwkernelcuda
rwkernelcuda: runtimec3
	cmake --build build/runtimec3 --target rwkernelcuda -j
	cmake --install build/runtimec3 --prefix "$(CURDIR)" --component Tools

runtimec3: v9
	cmake -S runtimec3 -B build/runtimec3 -DCMAKE_BUILD_TYPE=Release -DKVLANG_CUDA=$(KVLANG_CUDA) \
	  -DFETCHCONTENT_SOURCE_DIR_DEEPX_HEAP_CUDA="$(DEEPX_HEAP_CUDA_SOURCE)" \
	  -DKVLANG_RWKERNEL_DIRECTORIES="$(KVLANG_RWKERNEL_DIRECTORIES)" \
	  -DKVSPACE_INCLUDE_DIRECTORY="$(KVSPACE_INCLUDE_DIRECTORY)"
	cmake --build build/runtimec3 --target kvlangrun -j
	cmake --install build/runtimec3 --prefix "$(CURDIR)" --component Runtime

runtimec2:
	cmake -S oldhero/runtimec2 -B build/runtimec2 -DCMAKE_BUILD_TYPE=Release
	cmake --build build/runtimec2 --target kvlang_runtimec2 binircompiler -j

KVSPACE_INCLUDE_DIRECTORY ?= $(if $(strip $(KVSPACE_SRC)),$(abspath $(KVSPACE_SRC))/include,)

kvspace_require = $(if $(strip $($(1))),,$(error 缺少 $(1)：兄弟仓库不是默认值，请显式传入。例：make $(2) $(1)=/path/to/$(3)))

# ── 陈旧 .so 闸 ──────────────────────────────────────────────────────
# **「链接成功」不等于「链接的是当前的库」。**
#
# 为什么链接器没早报：`--no-allow-shlib-undefined` 只在被引用的符号**完全不存在**时
# 出声；「符号存在但是旧名字」它检查不到，因为旧名字并不在它的观察范围内。
#
# 判据：lib/ 下的 .so **不得**对已迁走/已删除的 API 存在未定义引用。这些名字是
# 历史遗留的黑名单，只增不减——名字一旦迁走，任何库再引用它都是陈旧产物。
#
# **闸挂在消费侧（构建入口），不挂在拷贝之后。** 挂在拷贝后的闸恒绿：`cp` 每次都用
# 新构建覆盖目标，闸检查的一定是刚拷进去的新货——「测试通过是因为它测的东西必然
# 成立」。闸要抓的是**没有任何 target 负责的残留**（`libkvlang_runtimec_scaffold.so`
# 混进发布包就是这种），所以要在构建开始/打包之前扫整个目录。
STALE_UNDEFINED_PATTERN := kvspaceXvalueHeadNew|kvspaceNewPtr|kvspaceNewChar|kvspaceNewBool|kvspaceNewInt64|kvspaceNewFloat64|kvspaceCoordCmp|kvspaceCoordIsCoord|kvspaceParseCoord|kvspaceConst$$
kvspace_stale_gate = @test -f "$(1)" || { echo "闸：$(1) 不存在"; exit 1; }; \
	if nm -D --undefined-only "$(1)" 2>/dev/null | grep -Eq '$(STALE_UNDEFINED_PATTERN)'; then \
	  echo "闸：$(1) 引用了已迁走/已删除的 API："; \
	  nm -D --undefined-only "$(1)" | grep -E '$(STALE_UNDEFINED_PATTERN)' | sed 's/^/  /'; \
	  echo "  这是陈旧产物（上次构建的残留被当成了输入）。先删掉它再重跑：rm -f $(1)"; \
	  exit 1; \
	fi

# 对 lib/ 下**每一个** .so/.dylib 过闸。
#
# 单条 recipe 里的 `$(call ...)` 用 foreach 拼会拼成一整行（宏内是 `; \` 续行），
# 拼出来就是 shell 语法错——所以这里用 make 的换行变量分隔，每个文件一条命令。
# release.yml 在打包前调它：`find`/通配收进 lib/ 的残留在那里最贵（直接发给用户）。
define STALE_GATE_NEWLINE


endef

# ── bin/ 的残留闸 ────────────────────────────────────────────────────
# `bin/` 与 `lib/` 一样是持久目录，同样会被上一次构建的产物污染，而可执行文件没有
# 符号表可查（多半是 strip 过或静态链接），所以判据换成**「这个文件该由哪个 target
# 重建」**：白名单里没有的名字，就是没人负责的残留。
#
# 真实的坑（coding3 踩的）：`bin/kv_runner` 是 21:55 的旧二进制，按旧算子名找不到
# handler 直接走 FOREIGN，语料从 164 掉到 160——**差点被报成性能/功能回归**。
#
# 为什么不「每次全量重建」：那样会让人想绕开闸。闸只回答「这个文件是不是该有人
# 负责」，指到 target 为止，重建由人决定。
#
# 白名单格式：文件名 = 产出它的 target。加新产物时同步加一行——漏加的症状是闸红，
# 而那正是我们要的（白名单缺项会立刻暴露，不会静默放过）。
#
# **白名单只列「现在真能构建、且构建出来真能用」的产物。** 加一条进白名单等于承认
# 这个产物是当前的、可用的。
#
BIN_OWNERS := \
	kvspace=kvspace-cli \
	kvlang=runtimec3 \
	rwkernelcuda=rwkernelcuda \
	rwkernelglsl=rwkernelglsl \
	v9=v9 \
	kvlanglayout=kvlanglayout \
	rwkernellayout=rwkernellayout

# 两个判据，各一次集合运算，无循环、无 case、无标志位：
#   1. actual − keys 非空 → `bin/` 里有不属于任何 target 的文件（陈旧残留）
#   2. 名字在但不是普通文件 → 目录 / 断链（`ls` 列得出、`-f` 为假的那类）
#
# **没有 `keys − actual`（「某 target 未产出」）这一条**，虽然集合差写起来对称。
# 为什么：闸的职责是「`bin/` 里不能有没归属的陈旧产物」，不是「所有 target 都必须
# 已构建」——后者是构建图的事。
#   - release 只跑 layout / kvspace-cli / runtimec-lib，**从不跑 runtimec_runner**，
#     于是 `bin/` 里本就没有 kv_runner / kvlangrun；
#   - `stale-gate` → `bin-gate` 挂在**所有构建入口**上，干净树 `bin/` 为空时
#     `keys − actual` 等于全部四条，`make` 在起手第一步就红。
# 两条都不是特例，是「判据管错了对象」。删掉它是**减分支**，不是加兜底。
#
# 用临时文件而不是 `<(...)`：进程替换是 bash 扩展，make 默认走 `/bin/sh`。
# 为一条闸给整个 Makefile 设 `SHELL := /bin/bash` 是拿全局换局部。
bin-gate:
	@k=$$(mktemp); a=$$(mktemp); \
	printf '%s\n' $(BIN_OWNERS) | cut -d= -f1 | sort > "$$k"; \
	ls -1 $(BIN) 2>/dev/null | sort > "$$a"; \
	trap 'rm -f "$$k" "$$a"' EXIT; \
	unexpected=$$(comm -13 "$$k" "$$a"); \
	notfile=$$(find $(BIN) -mindepth 1 -maxdepth 1 ! -type f 2>/dev/null | xargs -r -n1 basename | sort); \
	[ -z "$$unexpected" ] || { echo "闸：$(BIN)/ 里有不属于任何 target 的文件："; printf '%s\n' "$$unexpected"; exit 1; }; \
	[ -z "$$notfile" ]    || { echo "闸：以下名字在但不是普通文件（目录 / 断链）："; printf '%s\n' "$$notfile"; exit 1; }
	@echo "闸：$(BIN)/ 下全部可执行有归属"

stale-gate: bin-gate
	@$(foreach f,$(wildcard $(LIB)/*.so* $(LIB)/*.dylib),$(call kvspace_stale_gate,$(f))$(STALE_GATE_NEWLINE))
	@echo "闸：$(LIB)/ 下全部库通过"

kvspace-libs: kvspace-frontend kvlang-xvalue kvspace-durable-lib
	$(MAKE) kvlanglayout runtimec3
	$(MAKE) kvspace-cli
	$(MAKE) check-kvspace-head

# kvspace 的构建**不需要** libkvlang_xvalue.so：085 把语言层命令迁走后，kvspace CLI
# 只做存储子命令、零引用 kvlang 符号。原先那条「CLI 造值要用语言层构造器」是迁移前
# 的遗留，它顺带造成了一个循环依赖（kvspace-frontend 要 .a → .a 要 libkvspace），
# 从干净树构建必死在起手第一环。既不必要又致故障，删掉。
# kvspace 的两个 header-only 依赖（blockmalloc / slotsboxmalloc）由 `ci/deps.sh`
# 装到平台最终位置（Linux `/usr/include`、macOS `/usr/local/include`），kvspace 的
# `find_path` 候选就覆盖这两处——所以这里不再传任何 `-D`。
#
# 曾经这里有个条件变量：repo `include/` 有头就传 repo 路径、否则让 kvspace 走系统候选。
# 那是在给「repo 内的依赖副本」打补丁——副本本身是二义来源（runtimec 的 stale-copy
# 闸要求 `include/kvspace/` 不存在，别的消费者又要求它存在），补丁只能让两边轮流出红。
# 依赖统一装系统最终位置之后，副本消失，条件分支也就不需要了。
kvspace-frontend: stale-gate
	@$(call kvspace_require,KVSPACE_SRC,kvspace-frontend,kvspace)
	cmake -S "$(KVSPACE_SRC)" -B build/kvspace -DCMAKE_BUILD_TYPE=Release
	cmake --build build/kvspace --target kvspace -j
	find -L build/kvspace -maxdepth 1 \( -name 'libkvspace.*.dylib' -o -name 'libkvspace.so.*' \) \
	  ! -samefile build/kvspace/libkvspace.$(SHARED_LIBRARY_SUFFIX) -exec rm -f {} +
	mkdir -p $(LIB)
	rm -f $(LIB)/libkvspace.*.dylib $(LIB)/libkvspace.so.*
	cp -P build/kvspace/libkvspace.* $(LIB)/

KVLANG_XVALUE_COMMIT := $(shell python3 -c 'import json; print(json.load(open("deps.json"))["kvlangxvalue"])')
KVLANG_XVALUE_SOURCE := build/dependencies/kvlangxvalue/$(KVLANG_XVALUE_COMMIT)
KVLANG_XVALUE_BUILD := build/kvlangxvalue/$(KVLANG_XVALUE_COMMIT)

$(KVLANG_XVALUE_SOURCE)/CMakeLists.txt:
	git init -q "$(KVLANG_XVALUE_SOURCE)"
	git -C "$(KVLANG_XVALUE_SOURCE)" fetch --depth=1 --no-tags https://github.com/array2d/kvlangxvalue.git "$(KVLANG_XVALUE_COMMIT)"
	git -C "$(KVLANG_XVALUE_SOURCE)" checkout --quiet --detach "$(KVLANG_XVALUE_COMMIT)"

.PHONY: webassembly
webassembly: $(KVLANG_XVALUE_SOURCE)/CMakeLists.txt
	bash tool/webassembly/build.sh "$(KVLANG_XVALUE_SOURCE)"

kvlang-xvalue: kvspace-frontend $(KVLANG_XVALUE_SOURCE)/CMakeLists.txt
	test "$$(git -C "$(KVLANG_XVALUE_SOURCE)" rev-parse HEAD)" = "$(KVLANG_XVALUE_COMMIT)"
	git -C "$(KVLANG_XVALUE_SOURCE)" diff --exit-code HEAD
	cmake -S "$(KVLANG_XVALUE_SOURCE)" -B "$(KVLANG_XVALUE_BUILD)" -DCMAKE_BUILD_TYPE=Release \
	  -DKVLANG_XVALUE_BUILD_KVI=OFF -DBUILD_TESTING=ON -DCMAKE_BUILD_RPATH="$(CURDIR)/$(LIB)" \
	  -DKVLANG_KVSPACE_INCLUDE_DIRECTORY="$(KVSPACE_INCLUDE_DIRECTORY)" \
	  -DKVLANG_KVSPACE_LIB_DIRECTORY="$(CURDIR)/$(LIB)"
	cmake --build "$(KVLANG_XVALUE_BUILD)" --target kvlang_xvalue -j
	cmake --install "$(KVLANG_XVALUE_BUILD)" --prefix "$(CURDIR)/build/dependencies"
	cp -p build/dependencies/lib/libkvlang_xvalue.$(SHARED_LIBRARY_SUFFIX) $(LIB)/

kvspace-durable-lib: stale-gate
	@$(call kvspace_require,KVSPACE_DUR_SRC,kvspace-durable-lib,kvspace-durable)
	cargo build --release --manifest-path "$(KVSPACE_DUR_SRC)/Cargo.toml"
	mkdir -p $(BACKEND)
	cp -P "$(KVSPACE_DUR_SRC)/target/release/libkvspace_durable.so" $(BACKEND)/libkvspace_durable.so.1

# kvspace CLI 由前端仓的 CMake 目标产出（cli/ 独立 Cargo 项目），装到 bin/。
kvspace-cli: kvspace-frontend
	@$(call kvspace_require,KVSPACE_SRC,kvspace-cli,kvspace)
	mkdir -p $(BIN)
	cmake --build build/kvspace --target kvspace-cli
	cp "$(KVSPACE_SRC)/cli/target/release/kvspace" $(BIN)/kvspace

check-kvspace-head: kvlang-xvalue
	cmake --build "$(KVLANG_XVALUE_BUILD)" -j
	ctest --test-dir "$(KVLANG_XVALUE_BUILD)" --output-on-failure --no-tests=error

.PHONY: rwkernelglsl
rwkernelglsl: rwkernellayout

rwkernellayout: stale-gate kvlang-xvalue
	cargo build --release --locked --manifest-path rwkernellayout/Cargo.toml
	mkdir -p $(BIN)
	cp rwkernellayout/target/release/rwkernellayout $(BIN)/
	cp rwkernellayout/target/release/rwkernelglsl $(BIN)/

kvlanglayout: stale-gate kvlang-xvalue
	cargo build --release --locked --manifest-path kvlanglayout/Cargo.toml
	mkdir -p $(BIN) $(LIB)
	cp kvlanglayout/target/release/kvlanglayout $(BIN)/
	cp kvlanglayout/target/release/libkvlanglayout.$(SHARED_LIBRARY_SUFFIX) $(LIB)/
ifeq ($(shell uname -s),Darwin)
	install_name_tool -id @rpath/libkvlanglayout.dylib $(LIB)/libkvlanglayout.dylib
	codesign --force --sign - $(LIB)/libkvlanglayout.dylib
endif

# json 扩展（extruntime_tutorial/go/json）→ bin/json-rwkernelext。
#
# **不归档**：它是扩展 runtime 实现，只是升级优先级靠后。**当前不在 all 里**
# （见上面 all 的注释），需要时显式 `make json`。
#
# **当前预期失败**：源码仍调 13 处旧 kvspace 符号（WriteInPlace/WriteNewPlace/
# Get/SetValue/ListLen/ListAt/Del/DelTree/Mkindex/NewChar），且 cgo LDFLAGS 链
# -lkvlang_runtimec2——该 .so 已随 c2 归档从 bin/ 删除，不会伪造恢复。
# 等 TASK-042（runtimec 补齐扩展 ABI）后升级源码并重建。
json:
	cd extruntime_tutorial/go/json && CGO_LDFLAGS="-L$(CURDIR)/$(LIB) -lkvspace" go build -o ../../../bin/json-rwkernelext ./cmd/

oldhero:
	cd oldhero/oldgo && go build -ldflags="-s -w" -o ../../bin/kvlang-go ./cmd/kvlang/

clean:
	rm -rf $(BIN) $(LIB) build
	cargo clean --manifest-path kvlanglayout/Cargo.toml
	cargo clean --manifest-path rwkernellayout/Cargo.toml

# ── 安装态清理（install 的逆操作，kvspace / kvlang 生态） ─────────────────
#   make clear         删 .so（/usr/lib、/usr/lib/kvspace、/lib、/usr/local/lib …）+ 可执行
#   make clear-headers 再删头（/usr/include/kvspace、/usr/include/kvlang …）
#   make clear-all     clear + clear-headers
# 注：/lib、/bin 多为指向 /usr 的符号链接，重复删同一文件无副作用。
SUDO    ?= sudo
LIBDIRS := /usr/lib/kvspace /usr/lib/x86_64-linux-gnu /usr/lib /lib/x86_64-linux-gnu /lib /usr/local/lib
BINDIRS := /usr/bin /bin /usr/local/bin
BINS    := kvlang kvlanglayout rwkernellayout kvspace rwkernelcuda rwkernelglsl
HDRDIRS := /usr/include/kvspace /usr/include/kvlang /usr/local/include/kvspace /usr/local/include/kvlang
PCDIRS  := /usr/lib/x86_64-linux-gnu/pkgconfig /usr/lib/pkgconfig /usr/local/lib/pkgconfig

status:
	@echo "── 库 ──"
	@for d in $(LIBDIRS); do ls -1 $$d/libkvspace*.so* $$d/libkvlang*.so* 2>/dev/null | sed 's|^|  |'; done; true
	@for d in $(PCDIRS); do [ -e $$d/kvspace.pc ] && echo "  $$d/kvspace.pc"; done; true
	@echo "── 可执行 ──"
	@for d in $(BINDIRS); do for b in $(BINS); do [ -e $$d/$$b ] && echo "  $$d/$$b"; done; done; true
	@echo "── 头 ──"
	@for d in $(HDRDIRS); do [ -e $$d ] && echo "  $$d"; done; true

clear:
	@for d in $(LIBDIRS); do $(SUDO) rm -f $$d/libkvspace*.so* $$d/libkvlang*.so*; done
	@for d in $(PCDIRS); do $(SUDO) rm -f $$d/kvspace.pc; done
	@for d in $(BINDIRS); do for b in $(BINS); do $(SUDO) rm -f $$d/$$b; done; done
	@$(SUDO) ldconfig 2>/dev/null || true
	@echo "✅ clear：已删 kvspace/kvlang 的 .so 与可执行"

clear-headers:
	@$(SUDO) rm -rf $(HDRDIRS)
	@echo "✅ clear-headers：已删头文件"

clear-all: clear clear-headers
