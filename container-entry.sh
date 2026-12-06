#!/bin/sh
set -eu

logs=$(mktemp -d)
status=0
python3 /demo/check.py --logs "$logs/run" || status=$?
if [ "$status" -ne 0 ]; then
    for log in "$logs/run/broker.log" "$logs/run/guest.log" "$logs/run/subscriber.log"; do
        if [ -f "$log" ]; then
            printf '\n== %s ==\n' "${log##*/}"
            tail -n 40 "$log"
        fi
    done
fi
exit "$status"
