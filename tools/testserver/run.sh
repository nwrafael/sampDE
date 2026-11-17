#!/bin/sh
# Compiles the test gamemode and runs the local open.mp server from .dev/server.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
server="$root/.dev/server"
here="$root/tools/testserver"
cd "$server"
LD_LIBRARY_PATH=qawno ./qawno/pawncc "$here/sampde_test.pwn" -iqawno/include -ogamemodes/sampde_test.amx -d3 -O1 >/dev/null
exec ./omp-server -c announce=false -c enable_query=true -c "pawn.main_scripts=[\"sampde_test 1\"]" -c logging.use_timestamp=false "$@"
