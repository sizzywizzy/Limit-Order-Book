#!/usr/bin/env bash
# Checks that every C++ source file is formatted the way .clang-format says,
# or rewrites the ones that are not.
#
#   scripts/format.sh          check; exit 1 and list the files that differ
#   scripts/format.sh --fix    rewrite them in place
#
# Needs clang-format 18.1.8, the version CI uses:
#   pip install clang-format==18.1.8
# Set CLANG_FORMAT to use a binary that is not on PATH.
set -euo pipefail
cd "$(dirname "$0")/.."

CF="${CLANG_FORMAT:-clang-format}"
if ! command -v "$CF" >/dev/null 2>&1; then
    echo "clang-format not found. Install it with: pip install clang-format==18.1.8" >&2
    exit 2
fi
case "$("$CF" --version)" in
    *"18.1.8"*) ;;
    *) echo "warning: $("$CF" --version); CI uses 18.1.8 and may disagree" >&2 ;;
esac

mapfile -t FILES < <(git ls-files --cached --others --exclude-standard \
    -- '*.hpp' '*.cpp' | sort)

if [ "${1:-}" = "--fix" ]; then
    "$CF" -i "${FILES[@]}"
    echo "formatted ${#FILES[@]} files"
else
    "$CF" --dry-run --Werror "${FILES[@]}"
    echo "${#FILES[@]} files are formatted"
fi
