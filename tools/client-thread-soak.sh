#!/bin/bash
# client-thread-soak.sh <build-dir> [connections] - control-socket connections must not leave
# threads behind. Starts <build-dir>/als-dimmer on a private copy of config_simulation.json (its
# own socket, port, state and files under a temp dir), makes N (300) status connections with
# <build-dir>/als-dimmer-client, alternating Unix and TCP, and prints VmData / RssAnon before and
# after (PAR=k: k clients at a time) plus the last "Client threads: N" debug line (the handler threads still held). Before the
# fix VmData grew by one 8 MB thread stack per connection; after it, it stays flat.
set -eu
B=$(cd "${1:?usage: client-thread-soak.sh <build-dir> [connections]}" && pwd)
N=${2:-300}
PAR=${PAR:-1}   # parallel client lanes (both accept threads and the reaping at once)
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d /tmp/als-cts.XXXXXX)
PORT=$((20000 + RANDOM % 20000))
trap '[ -n "${P:-}" ] && kill "$P" 2>/dev/null; wait 2>/dev/null; rm -rf "$T"' EXIT
python3 - "$SRC/configs/config_simulation.json" "$T" "$PORT" <<'PY'
import grp, json, os, pwd, sys
src, t, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
j = json.load(open(src))
j['sensor']['file_path'] = t + '/lux.txt'
j['output']['file_path'] = t + '/brightness.txt'
c = j['control']
c['tcp_socket'].update(enabled=True, listen_port=port)
c['unix_socket'].update(enabled=True, path=t + '/s.sock', owner=pwd.getpwuid(os.getuid()).pw_name,
                        group=grp.getgrgid(os.getgid()).gr_name)
c['state_file'] = t + '/state.json'
j['privacy_light'] = {'enabled': False}
j['privacy_mode'] = {'enabled': False}
json.dump(j, open(t + '/config.json', 'w'), indent=1)
open(t + '/lux.txt', 'w').write('100\n')
PY
"$B/als-dimmer" --config "$T/config.json" --foreground --log-level debug > "$T/log" 2>&1 & P=$!
for _ in $(seq 1 50); do [ -S "$T/s.sock" ] && break; sleep 0.1; done
mem() { awk '/^(VmData|RssAnon):/ { printf "%s %s kB  ", $1, $2 }' "/proc/$P/status"; }
CL="$B/als-dimmer-client"
"$CL" --use-unix-socket --socket="$T/s.sock" --status > /dev/null
sleep 0.5
echo "before: $(mem)"
lane() {
    for i in $(seq "$1" "$PAR" "$N"); do
        if [ $((i % 2)) = 0 ]; then "$CL" --port="$PORT" --status > /dev/null
        else "$CL" --use-unix-socket --socket="$T/s.sock" --status > /dev/null; fi
    done
}
LANES=()
for l in $(seq 1 "$PAR"); do lane "$l" & LANES+=($!); done
wait "${LANES[@]}"
sleep 0.5
echo "after $N connections: $(mem) live threads $(find /proc/$P/task -mindepth 1 -maxdepth 1 | wc -l)"
echo "last: $(grep -o 'Client threads: [0-9]*' "$T/log" | tail -1)"
