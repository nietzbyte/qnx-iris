#!/usr/bin/env bash
# Run inside the Linux SDP container. Mount an external host directory as $1.
set -eo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
if [[ $# -lt 1 || $# -gt 2 || ! -d $1 ]]; then
    echo "Usage: $0 <mounted VM output directory> [probe directory]" >&2
    exit 2
fi
probe_dir=${2:-"$repo/build/qnx"}
if [[ $# == 1 && ! -x "$probe_dir/iris-platform" ]]; then
    probe_dir="$repo/build/qnx-direct"
fi
probe_dir=$(cd "$probe_dir" && pwd)
image_dir=$(mktemp -d "$(cd "$1" && pwd)/guest-XXXXXX")
cd "$image_dir"
echo "VM directory: $image_dir"
exec > >(tee build.log) 2>&1
if [[ -z ${QNX_TARGET:-} ]]; then
    source /root/qnx800/qnxsdp-env.sh
fi
mkdir -p local/snippets
snippet=local/snippets/data_files.iris
printf 'iris/recorder.json=%s/config/recorder.json\n' "$repo" >> "$snippet"
printf 'iris/platform-smoke.kev=%s/tests/fixtures/qnx-x86_64/platform-smoke.kev\n' "$repo" >> "$snippet"
if [[ ${IRIS_LAB_AUTOSTART:-0} == 1 ]]; then
    printf 'iris/guest-session.sh=%s/lab/qnx/guest-session.sh\n' "$repo" >> "$snippet"
    printf 'iris/incident-Demo01/manifest.json=%s/lab/qnx/demo-incident.json\n' "$repo" >> "$snippet"
    printf 'iris/incident-Demo01/trace.kev=%s/tests/fixtures/qnx-x86_64/platform-smoke.kev\n' "$repo" >> "$snippet"
    printf 'iris/incident-Demo02/manifest.json=%s/lab/qnx/demo-deadline.json\n' "$repo" >> "$snippet"
    printf 'iris/incident-Demo02/trace.kev=%s/tests/fixtures/qnx-x86_64/demo-deadline.kev\n' "$repo" >> "$snippet"
fi
if [[ -n ${IRIS_BENCHMARK_DB:-} ]]; then
    [[ -f $IRIS_BENCHMARK_DB ]] || { echo "Missing benchmark database: $IRIS_BENCHMARK_DB"; exit 1; }
    printf 'iris/benchmark.sqlite=%s\n' "$IRIS_BENCHMARK_DB" >> "$snippet"
fi
queue=()
for target in iris irisctl iris-recorder iris-analyzerd iris-trace-parser iris-analysis-test iris-platform iris-sqlite-smoke iris-terminal-smoke iris-ipc-smoke iris-trace-smoke iris-pipe-baseline iris-deadline-workload; do
    binary="$probe_dir/$target"
    [[ -x $binary ]] || { echo "Missing probe: $binary"; exit 1; }
    queue+=("$binary")
    printf '[perms=0755] iris/%s=%s\n' "$target" "$binary" >> "$snippet"
done
# SQLite's ICU dependencies must be collected from the target ELF files too.
# Keep these libraries private to the probes under /data/iris/lib.
readelf=$(command -v ntox86_64-readelf || command -v readelf)
declare -A staged=()
for ((i=0; i < ${#queue[@]}; i++)); do
    dynamic=$("$readelf" -d "${queue[i]}")
    while IFS= read -r soname; do
        [[ -n $soname && -z ${staged[$soname]:-} ]] || continue
        library=$(find "$QNX_TARGET/x86_64" -name "$soname" -print -quit)
        [[ -f $library ]] || { echo "Missing target runtime: $soname"; exit 1; }
        library=$(readlink -f "$library")
        printf 'iris/lib/%s=%s\n' "$soname" "$library" >> "$snippet"
        staged[$soname]=1
        queue+=("$library")
    done < <(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' <<< "$dynamic")
done
for name in tracelogger traceprinter; do
    binary=$(find "$QNX_TARGET/x86_64" -name "$name" -print -quit)
    if [[ -f $binary ]]; then
        printf '[perms=0755] iris/%s=%s\n' "$name" "$binary" >> "$snippet"
    fi
done

mkqnximage --type=qemu --arch=x86_64 --build
echo "Image build finished"
find output -maxdepth 2 -type f -print
