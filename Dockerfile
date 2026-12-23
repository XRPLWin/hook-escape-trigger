# Toolchain for building the hooks. build.sh builds two images from this file
# with --target:
#
#   toolchain  clang + hook-cleaner, on Debian bookworm
#   guard      guard-checker, on Debian trixie
#
# They cannot share a base: guard-checker's release binary needs a newer
# libstdc++ (GLIBCXX_3.4.32) than bookworm has, and the compiler stays on
# bookworm so the built wasm does not change with a newer clang.

FROM debian:bookworm-slim AS toolchain

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      clang lld make gcc libc-dev git ca-certificates \
 && rm -rf /var/lib/apt/lists/*

# Pinned to a commit, so the build does not change when upstream moves.
ARG HOOK_CLEANER_REF=b856a3614c00361f108d07379f5892e7347bb994
RUN git clone https://github.com/XRPLF/hook-cleaner-c /tmp/hook-cleaner \
 && cd /tmp/hook-cleaner \
 && git checkout "${HOOK_CLEANER_REF}" \
 && make \
 && install -m 0755 hook-cleaner /usr/local/bin/hook-cleaner \
 && rm -rf /tmp/hook-cleaner

WORKDIR /hook


# guard-checker runs the same loop-guard validation xahaud applies at SetHook,
# so a bad module fails here rather than on ledger. tequdev/guard-checker builds
# from xahaud itself and tracks its releases. A release binary, pinned by tag
# and sha256.
FROM debian:trixie-slim AS guard

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates curl libstdc++6 \
 && rm -rf /var/lib/apt/lists/*

ARG GUARD_CHECKER_VERSION=v0.1.1
RUN set -eux; \
    case "$(dpkg --print-architecture)" in \
      amd64) asset=guard-checker-linux-x64-gnu; \
             sha=5320dec78b6138fa103c313957584af3d0a9ae7a028f47077852ad8b747f271d ;; \
      arm64) asset=guard-checker-linux-arm64-gnu; \
             sha=59a1100bdd84331e3612ca80f6e624a7fc748c71a57c041915899b5564d7e1b7 ;; \
      *) echo "no guard-checker build for $(dpkg --print-architecture)" >&2; exit 1 ;; \
    esac; \
    curl -fsSL -o /tmp/guard-checker \
      "https://github.com/tequdev/guard-checker/releases/download/${GUARD_CHECKER_VERSION}/${asset}"; \
    echo "${sha}  /tmp/guard-checker" | sha256sum -c -; \
    install -m 0755 /tmp/guard-checker /usr/local/bin/guard-checker; \
    rm -f /tmp/guard-checker

WORKDIR /hook
