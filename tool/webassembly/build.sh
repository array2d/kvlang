set -euo pipefail
cd "$(dirname "$0")/../.."
if [[ $(uname) == Darwin ]]; then
    export PATH="$(brew --prefix llvm)/bin:$PATH"
fi
output="$PWD/build/webassembly"
export WASI_SYSROOT="$output/usr"
mkdir -p "$output"
if [[ ! -f "$WASI_SYSROOT/include/wasm32-wasip1/errno.h" ]]; then
    package=wasi-libc_0.0~git20260423.161b319-2_all.deb
    curl --retry 3 -fsSL "https://deb.debian.org/debian/pool/main/w/wasi-libc/$package" -o "$output/wasi-libc.deb"
    echo "1051dbb0a5e6d3f709de83b6afb423e07a8ab19a9e9f12ef20ff902131e7b8bc  $output/wasi-libc.deb" | shasum -a 256 -c -
    ar p "$output/wasi-libc.deb" data.tar.xz | tar -xJf - -C "$output"
fi
for name in blockmalloc nestedslotboxmalloc; do
    revision=$(python3 -c "import json; print(json.load(open('deps.json'))['$name'])")
    if [[ ! -f "$output/$name-$revision" ]]; then
        curl --retry 3 -fsSL "https://codeload.github.com/array2d/$name/tar.gz/refs/tags/$revision" |
            tar -xzf - --strip-components=1 -C "$WASI_SYSROOT" "$name-${revision#v}/include"
        touch "$output/$name-$revision"
    fi
done
manifest=tool/webassembly/Cargo.toml
KVSPACE_SOURCE=$(cargo metadata --locked --format-version 1 --manifest-path "$manifest" | python3 -c '
import json, sys
from pathlib import Path
print(next(Path(package["manifest_path"]).parents[2] for package in json.load(sys.stdin)["packages"] if package["name"] == "kvspace"))
')
export KVSPACE_SOURCE
export KVLANG_XVALUE_SOURCE="$PWD/$1"
native="$output/native"
cmake -S "$KVSPACE_SOURCE" -B "$native/kvspace" -DBUILD_TESTING=OFF \
    -DKVSPACE_blockmalloc_INCLUDE_DIRECTORY="$WASI_SYSROOT/include" \
    -DKVSPACE_nestedslotboxmalloc_INCLUDE_DIRECTORY="$WASI_SYSROOT/include"
cmake --build "$native/kvspace" --target kvspace --parallel
cmake -S "$KVLANG_XVALUE_SOURCE" -B "$native/kvlangxvalue" -DBUILD_TESTING=OFF -DKVLANG_XVALUE_BUILD_KVI=OFF \
    -DKVLANG_KVSPACE_INCLUDE_DIRECTORY="$KVSPACE_SOURCE/include" -DKVLANG_KVSPACE_LIB_DIRECTORY="$native/kvspace"
cmake --build "$native/kvlangxvalue" --target kvlang_xvalue --parallel
RUSTFLAGS="-Lnative=$native/kvspace -Lnative=$native/kvlangxvalue/lib -Clink-arg=-Wl,-rpath,$native/kvspace -Clink-arg=-Wl,-rpath,$native/kvlangxvalue/lib" \
    cargo build --locked --manifest-path rwkernellayout/Cargo.toml --target-dir "$native" --bin rwkernellayout
export RWKERNEL_LAYOUT_EXECUTABLE="$native/debug/rwkernellayout"
cargo build --release --target wasm32-wasip1 --locked --manifest-path "$manifest" \
    --config 'target.wasm32-wasip1.kvspace.rustc-link-lib=[]'
