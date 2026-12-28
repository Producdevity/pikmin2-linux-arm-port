#!/usr/bin/env bash
# Checks the formatting and lint of the repository's own files. --fix formats them first.
set -uo pipefail
cd "$(dirname "$0")/.." || exit 2

case "${1:-}" in
    '' | --fix) ;;
    *)
        echo "usage: tools/lint.sh [--fix]" >&2
        exit 2
        ;;
esac

status=0
need() {
    grep -qE "(^|[v ])${2//./\\.}( |$)" <<< "$("$1" --version 2>&1)" && return
    echo "$1 $2 is required. .github/workflows/lint.yml shows how to install it." >&2
    status=2
}
need clang-format 23.1.4
need shfmt 3.14.1
need shellcheck 0.11.0
need ruff 0.17.3
[ "$status" = 0 ] || exit "$status"

on() {
    local kind=$1 patterns
    shift
    case "$kind" in
        c) patterns=('*.c' '*.cpp' '*.h' '*.hpp') ;;
        shell) patterns=('*.sh' '*-prepare') ;;
        python) patterns=('*.py') ;;
    esac
    git ls-files -z --cached --others --exclude-standard -- "${patterns[@]}" ':!third_party' ':!vendor' |
        xargs -0 "$@" || status=1
}

if [ "${1:-}" = --fix ]; then
    on c clang-format -i
    on shell shfmt -w
    on python ruff check --quiet --select I --fix
    on python ruff format --quiet
fi
on c clang-format --dry-run -Werror
on shell shfmt -d
on shell shellcheck
on python ruff format --quiet --diff
on python ruff check --quiet
exit "$status"
