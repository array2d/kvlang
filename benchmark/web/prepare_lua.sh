set -euo pipefail

prefix="$PWD/build/benchmark-web"
directory=$(mktemp -d)
trap 'rm -rf "$directory"' EXIT
cd "$directory"
case $(uname -s) in
    Darwin) platform=macosx; openssl=$(brew --prefix openssl@3) ;;
    Linux) platform=linux; openssl=/usr ;;
    *) exit 1 ;;
esac
download() {
    archive=$(basename "$1")
    curl --fail --silent --show-error --location --retry 3 "$1" -o "$archive"
    printf '%s  %s\n' "$2" "$archive" | shasum -a 256 --check
    tar -xzf "$archive"
}
download https://www.lua.org/ftp/lua-5.4.8.tar.gz 4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae
download https://luarocks.org/releases/luarocks-3.12.2.tar.gz b0e0c85205841ddd7be485f53d6125766d18a81d226588d2366931e9a1484492
make -C lua-5.4.8 "$platform"
make -C lua-5.4.8 install INSTALL_TOP="$prefix"
cd luarocks-3.12.2
./configure --prefix="$prefix" --with-lua="$prefix"
make
make install
export PATH="$prefix/bin:$PATH"
export LIBRARY_PATH="$openssl/lib" CPATH="$openssl/include"
export HOME="$directory/home"
mkdir -p "$HOME"
luarocks install http 0.4-0 OPENSSL_DIR="$openssl" CRYPTO_DIR="$openssl" SSL_DIR="$openssl"
