#!/usr/bin/env bash
# Run on the Linux SDP host, including inside the qnx-host container.
set -eo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/qnx-validation
log=$(mktemp build/qnx-validation/build-XXXXXX)
echo "Build log: $log"

build_probes() {
    if [[ -z ${QNX_HOST:-} || -z ${QNX_TARGET:-} ]]; then
        local sdk_script=${1:-}
        if [[ -z $sdk_script ]]; then
            local candidates=()
            while IFS= read -r -d '' path; do
                candidates+=("$path")
            done < <(find /root /opt /usr/local -name qnxsdp-env.sh -print0)
            if (( ${#candidates[@]} != 1 )); then
                echo "Found ${#candidates[@]} SDP scripts. Pass the desired qnxsdp-env.sh path as an argument."
                printf '%s\n' "${candidates[@]}"
                return 1
            fi
            sdk_script=${candidates[0]}
        fi
        echo "Activating $sdk_script"
        source "$sdk_script"
    fi
    [[ -d "${QNX_TARGET:?}/x86_64" ]] || { echo "Missing QNX x86_64 target package"; return 1; }
    echo "QNX_HOST=$QNX_HOST"
    echo "QNX_TARGET=$QNX_TARGET"
    command -v qcc
    qcc -V
    local out=build/qnx
    if command -v cmake >/dev/null; then
        cmake -S . -B "$out" -DCMAKE_TOOLCHAIN_FILE=cmake/qnx-x86_64.cmake
        cmake --build "$out"
    else
        out=build/qnx-direct
        mkdir -p "$out"
        echo "CMake unavailable. Compiling directly with the QNX drivers."
        local cpp_flags=(-Vgcc_ntox86_64 -std=c++17 -D_QNX_SOURCE)
        q++ "${cpp_flags[@]}" src/recorder/main.cpp src/recorder/options.cpp src/recorder/spool.cpp -lcrypto -ltraceparser -ljson -o "$out/iris-recorder"
        local core=(src/core/reconstruction.cpp src/core/store.cpp src/parser/native.cpp)
        local clients=(src/daemon/{protocol,service}.cpp src/client/{client,queries,report}.cpp)
        q++ "${cpp_flags[@]}" "${core[@]}" "${clients[@]}" src/daemon/main.cpp -lsqlite3 -lcrypto -ltraceparser -o "$out/iris-analyzerd"
        q++ "${cpp_flags[@]}" "${core[@]}" "${clients[@]}" src/client/cli.cpp -lsqlite3 -lcrypto -ltraceparser -o "$out/irisctl"
        q++ "${cpp_flags[@]}" "${core[@]}" "${clients[@]}" src/client/tui.cpp -lsqlite3 -lcrypto -ltraceparser -lncurses -o "$out/iris"
        q++ "${cpp_flags[@]}" "${core[@]}" src/parser/main.cpp -lsqlite3 -lcrypto -ltraceparser -o "$out/iris-trace-parser"
        q++ "${cpp_flags[@]}" "${core[@]}" tests/analysis/core.cpp src/daemon/protocol.cpp -lsqlite3 -lcrypto -ltraceparser -o "$out/iris-analysis-test"
        qcc -Vgcc_ntox86_64 tests/smoke/platform.c -o "$out/iris-platform"
        q++ "${cpp_flags[@]}" tests/smoke/sqlite.cpp -lsqlite3 -o "$out/iris-sqlite-smoke"
        q++ "${cpp_flags[@]}" tests/smoke/terminal.cpp -lncurses -o "$out/iris-terminal-smoke"
        q++ "${cpp_flags[@]}" tests/smoke/ipc.cpp -o "$out/iris-ipc-smoke"
        q++ "${cpp_flags[@]}" workloads/deadline/main.cpp -o "$out/iris-deadline-workload"
        qcc -Vgcc_ntox86_64 tests/smoke/trace.c -ltraceparser -o "$out/iris-trace-smoke"
        q++ "${cpp_flags[@]}" workloads/baseline/pipe.cpp -o "$out/iris-pipe-baseline"
    fi
    local name binary description
    for name in iris irisctl iris-recorder iris-analyzerd iris-trace-parser iris-platform iris-sqlite-smoke iris-terminal-smoke iris-ipc-smoke iris-trace-smoke iris-pipe-baseline iris-deadline-workload; do
        binary="$out/$name"
        if command -v file >/dev/null; then
            description=$(file -b "$binary")
            echo "$binary: $description"
            [[ $description == *ELF* && $description == *x86-64* && $description == *ldqnx* ]] ||
                { echo "Unexpected binary format for $binary"; return 1; }
        else
            echo "Verify ELF interpreter on host: file $binary"
        fi
        sha256sum "$binary"
    done
}

build_probes "$@" 2>&1 | tee "$log"
