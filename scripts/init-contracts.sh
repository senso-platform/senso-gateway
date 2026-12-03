#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
url=https://github.com/senso-platform/senso-contracts.git
rev=6269c2417203b7cbb1c3f1ce740ae256242797b5
[[ -d .git || -f .git ]] || { echo 'Run git init at the repository root first.' >&2; exit 1; }
if git ls-files --stage contracts | grep -q '^160000 '; then
  git submodule update --init --recursive contracts
else
  if [[ ! -e contracts ]]; then
    if [[ $# -gt 0 ]]; then
      git clone --no-hardlinks "$1" contracts
      git -C contracts remote set-url origin "$url"
    else
      git clone "$url" contracts
    fi
  fi
  [[ -e contracts/.git ]] || { echo 'contracts exists but is not a Git checkout.' >&2; exit 1; }
  [[ -z "$(git -C contracts status --porcelain)" ]] || { echo 'Commit or stash local contracts changes first.' >&2; exit 1; }
  git -C contracts checkout --detach "$rev"
  git submodule add "$url" contracts
fi
[[ "$(git -C contracts rev-parse HEAD)" == "$rev" ]] || { echo 'Wrong contracts revision.' >&2; exit 1; }
echo "Contracts ready: $rev"
