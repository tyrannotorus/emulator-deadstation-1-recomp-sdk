#!/usr/bin/env bash
# Bring the psxrecomp submodule to its audited state: verify the pin, keep its agent instructions from
# auto-loading, and apply the local patches (patches/psxrecomp) not yet applied. Idempotent.
# The submodule is never updated from the network here; its nested submodules are never fetched.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
sub="$root/psxrecomp"
pin="a6deb9ca06cbbc90e2caa1475ac465cbc99ea28c"

head="$(git -C "$sub" rev-parse HEAD)"
[ "$head" = "$pin" ] || { echo "psxrecomp is at $head, expected the audited pin $pin" >&2; exit 1; }

# Upstream CLAUDE.md is an agent's instructions from another project: renamed, never followed.
if [ -e "$sub/CLAUDE.md" ]; then
  mv "$sub/CLAUDE.md" "$sub/UPSTREAM-AGENT-NOTES.untrusted.md"
fi

# How much of the series is applied: the first k patches, if undoing them (the last first) on a copy of the files the
# series touches gives the pin's. (A patch alone can't say: a later one may have changed its lines.)
patches=("$root"/patches/psxrecomp/*.patch)
n=${#patches[@]}
mapfile -t paths < <(sed -n -e 's|^--- a/\([^\t ]*\).*|\1|p' -e 's|^+++ b/\([^\t ]*\).*|\1|p' "${patches[@]}" | sort -u)
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
applied_through() {
  local k=$1 i p
  rm -rf "$tmp/t"
  mkdir -p "$tmp/t"
  for p in "${paths[@]}"; do
    if [ -e "$sub/$p" ]; then
      mkdir -p "$tmp/t/$(dirname "$p")"
      cp "$sub/$p" "$tmp/t/$p"
    fi
  done
  for ((i = k - 1; i >= 0; i--)); do
    (cd "$tmp/t" && git apply --reverse "${patches[$i]}" 2>/dev/null) || return 1
  done
  for p in "${paths[@]}"; do
    if git -C "$sub" cat-file -e "$pin:$p" 2>/dev/null; then
      git -C "$sub" show "$pin:$p" | cmp -s - "$tmp/t/$p" || return 1
    elif [ -e "$tmp/t/$p" ]; then
      return 1
    fi
  done
}
for ((k = n; k >= 0; k--)); do
  if applied_through "$k"; then
    [ "$k" -eq 0 ] || echo "already applied: $k patches, through $(basename "${patches[$((k - 1))]}")"
    for ((i = k; i < n; i++)); do
      git -C "$sub" apply "${patches[$i]}"
      echo "applied: $(basename "${patches[$i]}")"
    done
    exit 0
  fi
done
echo "psxrecomp's files are neither the pin's nor the pin's with the first patches applied: put them back" \
  "(git -C $sub checkout -- . and remove what the patches add), then run this again" >&2
exit 1
