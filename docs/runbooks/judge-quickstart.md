# Build and test IRIS on QNX 8.0

This guide builds the native IRIS tools and a local QEMU image from source. No physical device or IRIS-hosted service is needed.

## Prerequisites

- A Linux x86_64 build environment (a Linux VM or container is fine) with Bash and [QNX SDP 8.0](https://qnx.software/en/developers/get-started/qnx-everywhere) installed and activated. Use your own license and the [official SDP installation guide](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.qnxsdp.quickstart/topic/about.html).
- The QNX x86_64 target packages, `mkqnximage`, an instrumented kernel and tracing tools, and target headers/libraries for `libtraceparser`, SQLite, OpenSSL Crypto, `libjson` and ncurses. The build script uses CMake if available (3.20 or newer); otherwise it invokes `qcc`/`q++` directly. Use an SDP install that includes both development and runtime components.
- A machine with `qemu-system-x86_64`, Expect, and an interactive terminal to run the guest. It can be the Linux build host or a separate macOS/Linux machine. The acceptance scripts in this guide also use Python 3 for the deadline report check.

**Reference environment:** SDP baseline `8.0.0.00141T202311271501L`, GCC `12.2.0.01008T202610011452L` (`gcc_ntox86_64`), QNX guest `8.0.0` x86_64 (build `2026/10/30-09:10:05EDT`), QEMU `11.1.3` with TCG, 2 vCPUs, 1024 MiB, serial console, and no guest networking. The deadline smoke test uses 1 vCPU. The exact deadline miss can vary when recording a new trace.

## Build and prepare

Clone [the public repository](https://github.com/nietzbyte/qnx-iris) and run from its root in **Bash on the licensed Linux SDP host**. Adjust the environment-script path to your installation.

```bash
source "$HOME/qnx800/qnxsdp-env.sh"
qcc -V
command -v mkqnximage
bash lab/qnx/build-probes.sh

targets=build/qnx-direct
if command -v cmake >/dev/null; then targets=build/qnx; fi
export IRIS_LAB_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/iris/qnx-hackathon"
mkdir -p "$IRIS_LAB_DIR"
image_root=$(mktemp -d "$IRIS_LAB_DIR/build.XXXXXX")
IRIS_LAB_AUTOSTART=1 bash lab/qnx/build-vm.sh "$image_root" "$targets"
mkdir "$IRIS_LAB_DIR/image"
cp "$image_root"/guest-*/output/ifs.bin "$image_root"/guest-*/output/disk-qemu "$IRIS_LAB_DIR/image/"
```

Use a new `IRIS_LAB_DIR` if `image` already exists. The build installs IRIS, its runtime dependencies, and the two demo fixtures under `/data/iris` in the guest. If the SDK and emulator are on different machines, transfer only the resulting `ifs.bin` and `disk-qemu` to the emulator host's `IRIS_LAB_DIR/image` as permitted by your license. Do not commit or publish the guest image or SDK. Developers who already have the optional local `qnx-host` Docker image and `qnx-home` SDK volume may use `./lab/qnx/run-iris.sh --prepare` instead of the manual steps above.

## Run and inspect

From the repository root on the **emulator host**, set `IRIS_LAB_DIR` to the directory holding `image/` if needed, then run:

```sh
export IRIS_LAB_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/iris/qnx-hackathon"
./lab/qnx/run-iris.sh --snapshot
```

Wait for **State: ready** and **Incidents: 2**. Press **Enter**, choose **Missed deadline**, then press **Enter**. The summary shows the measured late completion, the deliberate wait in the controlled workload, and the limits of the evidence. Press **Tab**, then **Enter** to open the release record `incident-Demo02:4332`; **Esc** returns to the same link. Press **`3`** for the activity timeline, **`s`** to return to the summary, and **`q`** to reach the guest shell. These guest commands show the platform and an independently queryable finding:

```sh
uname -a
irisctl incidents list --json
irisctl events incident-Demo02 --type TASK_RELEASE --json
irisctl --db /data/iris-state/iris.sqlite3 report incident-Demo02 --format markdown
shutdown
```

`uname -a` should report QNX `8.0.0` and `x86_64`. The seeded trace shows one on-time release and a late second job with `lateness_ns: 21695347`. Snapshot mode discards guest changes; omit `--snapshot` to use the persistent lab disk. The recorder is off until explicitly started.

## Reproduce the checks

Run from the repository root on the **emulator host** with `IRIS_LAB_DIR` set as above. These tests use disposable guest disks or snapshots, not the persistent lab disk:

```sh
expect lab/qnx/test-launcher.exp "$IRIS_LAB_DIR/image"
expect lab/qnx/test-tui-ipc.exp "$IRIS_LAB_DIR/image"
expect lab/qnx/test-deadlines.exp "$IRIS_LAB_DIR/image" "$IRIS_LAB_DIR/image/disk-qemu"
```

The launcher test verifies seeded demos, manual capture, a source evidence jump, database backup/restore, persistence across restart, and snapshot isolation. The IPC test forces timeout and disconnect, then checks dashboard recovery. The deadline test records fresh SAT markers in QNX and compares the database and offline reports. Each prints a `PASS` line on success. See [validation history](../CONTEXT.md) for the observed results and their limits.
