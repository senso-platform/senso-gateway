#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
formatter="${CLANG_FORMAT:-clang-format-18}"
command -v "$formatter" >/dev/null || { echo 'Install clang-format-18 or set CLANG_FORMAT.' >&2; exit 127; }
case "${1:---check}" in
  --check) args=(--dry-run --Werror) ;;
  --apply) args=(-i) ;;
  *) echo "Usage: $0 [--check|--apply]" >&2; exit 2 ;;
esac
find iot-id-service/src iot-id-service/tests ids/src ids/include ids/tests gateway/src gateway/tests \
  -type f \( -name '*.cpp' -o -name '*.cc' -o -name '*.cxx' -o -name '*.h' -o -name '*.hpp' \) -print0 \
  | sort -z | xargs -0 -r "$formatter" --style=file "${args[@]}"
echo "C++ formatting ${1:---check}: OK ($formatter)"
