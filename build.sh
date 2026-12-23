#!/usr/bin/env bash
#
# Compiles escape.c and switch.c to build/*.wasm with the xahaucards hook toolchain:
# its docker images (clang + hook-cleaner, guard-checker) and its hook headers.
#
#   XAHAUCARDS=/path/to/xahaucards.com ./build.sh
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
XC="${XAHAUCARDS:-$(cd "$HERE/../../../.." && pwd)/xahaucards.com}"
INC="$XC/hook/include"

for img in xahaucards-hook-toolchain xahaucards-hook-guard; do
    docker image inspect "$img" >/dev/null 2>&1 || {
        echo "missing image $img: run $XC/hook/build.sh once" >&2; exit 1; }
done

mkdir -p "$HERE/build"

docker run --rm -v "$HERE:/hook" -v "$INC:/inc:ro" -w /hook xahaucards-hook-toolchain bash -c '
set -euo pipefail
for h in escape switch; do
    clang --target=wasm32-unknown-unknown -O2 -nostdlib -fno-builtin \
        -I /inc -Wl,--allow-undefined -Wl,--no-entry -Wl,--export=hook \
        -o build/raw-$h.wasm $h.c
    hook-cleaner build/raw-$h.wasm build/$h.wasm >/dev/null 2>&1
    rm -f build/raw-$h.wasm
done
'

for h in escape switch; do
    echo "$h:"
    docker run --rm -v "$HERE:/hook" -w /hook xahaucards-hook-guard guard-checker build/$h.wasm | grep -i "execution count\\|successful"
done

node --input-type=module -e "
import { readFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
for (const h of ['escape', 'switch']) {
  const wasm = readFileSync('$HERE/build/' + h + '.wasm');
  const ex = WebAssembly.Module.exports(new WebAssembly.Module(wasm)).map((x) => x.name);
  if (ex.join() !== 'hook') { console.error(h + ' exports: ' + ex.join()); process.exit(1); }
  console.log('built build/' + h + '.wasm (' + wasm.length + ' bytes) HookHash '
    + createHash('sha512').update(wasm).digest('hex').slice(0, 64).toUpperCase());
}
"
