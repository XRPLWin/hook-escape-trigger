#!/usr/bin/env bash
#
# Compiles escape.c and switch.c to build/*.wasm, then checks them the way
# xahaud's SetHook will (guard-checker). Needs docker and node.
#
#   ./build.sh
#
# The first run builds the two toolchain images from the Dockerfile.

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOOKS="escape switch"

for spec in toolchain guard; do
    img="hook-escape-trigger-$spec"
    if ! docker image inspect "$img" >/dev/null 2>&1; then
        echo "building image $img (first run only)"
        docker build -q --target "$spec" -t "$img" "$HERE" >/dev/null
    fi
done

mkdir -p "$HERE/build"

# --allow-undefined: every hook API call is an import xahaud supplies.
# --no-entry: a hook has no main. Only hook is exported (no cbak).
docker run --rm -v "$HERE:/hook" -w /hook hook-escape-trigger-toolchain bash -c '
set -euo pipefail
for h in '"$HOOKS"'; do
    clang --target=wasm32-unknown-unknown -O2 -nostdlib -fno-builtin \
        -I include -Wl,--allow-undefined -Wl,--no-entry -Wl,--export=hook \
        -o build/raw-$h.wasm $h.c
    hook-cleaner build/raw-$h.wasm build/$h.wasm >/dev/null 2>&1
    rm -f build/raw-$h.wasm
done
'

for h in $HOOKS; do
    echo "$h:"
    docker run --rm -v "$HERE:/hook" -w /hook hook-escape-trigger-guard guard-checker build/$h.wasm \
        | grep -i "execution count\|successful"
done

# HookHash is the SHA-512Half of the wasm: compare it with the HookHash of a
# Hook object on ledger to confirm the code there is this code.
HOOK_LIST="$HOOKS" node --input-type=module -e "
import { readFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
for (const h of process.env.HOOK_LIST.split(' ')) {
  const wasm = readFileSync('$HERE/build/' + h + '.wasm');
  const ex = WebAssembly.Module.exports(new WebAssembly.Module(wasm)).map((x) => x.name);
  if (ex.join() !== 'hook') { console.error(h + ' exports: ' + ex.join()); process.exit(1); }
  console.log('built build/' + h + '.wasm (' + wasm.length + ' bytes) HookHash '
    + createHash('sha512').update(wasm).digest('hex').slice(0, 64).toUpperCase());
}
"
