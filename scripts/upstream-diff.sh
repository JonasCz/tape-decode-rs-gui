#!/usr/bin/env bash
# Diff every copied/patched upstream file against the pinned submodule
# (plan §3.2, docs/UPSTREAM.md). The file list is docs/upstream-files.txt.
#
# Usage: scripts/upstream-diff.sh [--stat | --check | --upstream-changes] [PATH-FILTER]
#   (default)           unified diff upstream -> local for each entry
#   --stat              one line per entry: lines added/removed locally
#   --check             verify that every entry exists, that its provenance
#                       header names the submodule's checked-out commit, and
#                       that every `copy`/`patched` file still carries its
#                       header; exit 1 on any problem
#   --upstream-changes  for a bump: what changed upstream in each source file
#                       between the commit named in our header and the
#                       submodule's checked-out commit
#   PATH-FILTER         only entries whose local or upstream path contains it
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
manifest="$root/docs/upstream-files.txt"
mode="diff"
filter=""
for arg in "$@"; do
    case "$arg" in
        --stat) mode="stat" ;;
        --check) mode="check" ;;
        --upstream-changes) mode="changes" ;;
        -h|--help) sed -n '2,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "unknown option: $arg" >&2; exit 2 ;;
        *) filter="$arg" ;;
    esac
done

# Strip the provenance header (marker lines inclusive).
strip_header() {
    awk '/UPSTREAM-PROVENANCE/ {skip=1} !skip {print} /END-PROVENANCE/ {skip=0}' "$1"
}

# The submodule directory (third_party/<name>) of an upstream path.
submodule_of() {
    echo "$1" | cut -d/ -f1-2
}

# The commit named in a local file's provenance header.
header_commit() {
    sed -n '/UPSTREAM-PROVENANCE/,/END-PROVENANCE/s/.*[Uu]pstream commit: *\([0-9a-f]\{7,40\}\).*/\1/p' "$1" | head -n1
}

# Reference-only submodules (`update = none` in .gitmodules, e.g.
# third_party/vhs-decode for the HiFi port) are not checked out by
# `git submodule update`; fetch the pinned commit on first use.
ensure_submodule() {
    local sub="$1"
    if [[ -z "$(ls -A "$root/$sub" 2>/dev/null)" ]]; then
        echo "fetching $sub (pinned commit) ..." >&2
        git -C "$root" submodule update --init --checkout --depth 1 -- "$sub" >&2
    fi
}

status=0
tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT

while read -r kind local upstream _rest; do
    [[ -z "${kind:-}" || "$kind" == \#* ]] && continue
    if [[ -n "$filter" && "$local" != *"$filter"* && "$upstream" != *"$filter"* ]]; then
        continue
    fi
    lpath="$root/$local"
    upath="$root/$upstream"
    sub="$(submodule_of "$upstream")"
    ensure_submodule "$sub"
    case "$mode" in
        check)
            if [[ ! -f "$lpath" ]]; then echo "MISSING local:    $local"; status=1; continue; fi
            if [[ ! -f "$upath" ]]; then echo "MISSING upstream: $upstream ($kind of $local)"; status=1; continue; fi
            commit="$(header_commit "$lpath")"
            if [[ -z "$commit" ]]; then echo "NO HEADER:        $local"; status=1; continue; fi
            pinned="$(git -C "$root/$sub" rev-parse HEAD 2>/dev/null || echo unknown)"
            if [[ "$pinned" != "$commit"* ]]; then
                echo "STALE:            $local names $commit, $sub is at $pinned"
                status=1
            else
                echo "ok   $kind  $local"
            fi
            ;;
        stat)
            if [[ ! -f "$lpath" || ! -f "$upath" ]]; then echo "missing: $local / $upstream"; status=1; continue; fi
            if [[ "$kind" == "derived" ]]; then
                printf '%-8s %-12s %s  (%s)\n' "$kind" "n/a" "$local" "$upstream"
                continue
            fi
            strip_header "$lpath" > "$tmp"
            counts="$({ diff "$upath" "$tmp" || true; } | awk '/^>/ {a++} /^</ {d++} END {printf "+%d -%d", a, d}')"
            printf '%-8s %-12s %s  (%s)\n' "$kind" "$counts" "$local" "$upstream"
            ;;
        changes)
            commit="$(header_commit "$lpath")"
            echo "=== $upstream  ($kind of $local; ours from ${commit:-?})"
            if [[ -n "$commit" ]]; then
                rel="${upstream#"$sub"/}"
                git -C "$root/$sub" --no-pager diff --stat "$commit" HEAD -- "$rel" || status=1
                git -C "$root/$sub" --no-pager diff "$commit" HEAD -- "$rel" || status=1
            fi
            ;;
        diff)
            if [[ "$kind" == "derived" ]]; then
                echo "=== $local is DERIVED from $upstream: review by hand (see --upstream-changes)"
                continue
            fi
            if [[ ! -f "$lpath" || ! -f "$upath" ]]; then echo "missing: $local / $upstream"; status=1; continue; fi
            strip_header "$lpath" > "$tmp"
            echo "=== $kind: $upstream -> $local"
            diff -u --label "a/$upstream" --label "b/$local" "$upath" "$tmp" || true
            ;;
    esac
done < "$manifest"
exit "$status"
