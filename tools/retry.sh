#!/bin/sh
# Retry a command once for the rare QEMU boot self-check scheduler flake.
"$@" && exit 0
status=$?
echo "retry: $*" >&2
"$@"
exit $?
