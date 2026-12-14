# IRIS | Incident Reconstruction & Inspection System

**Find out what happened before a QNX process failed or missed a deadline.** IRIS records QNX kernel activity, reconstructs an incident in plain English, and lets engineers open the exact trace record behind a finding. It separates what the recording proves from what still needs investigation.

**QNX Global Hackathon category:** Developer Tooling & Host Tools. **Validated target:** QNX 8.0.0 x86_64 in QEMU, built with QNX SDP 8.0 and GCC 12.2.0 (`gcc_ntox86_64`). No physical target hardware is needed for the demo.

## Try the demo

Follow the [English build and testing guide](docs/runbooks/judge-quickstart.md) to build from source with your own licensed QNX SDP and boot the VM. It does not require a private Docker image, a shared SDK installation, or an IRIS account.

1. Press **Enter** to browse incidents, select **Missed deadline** (`incident-Demo02`), and press **Enter** again.
2. Read the job's release, deadline, and completion times. In the bundled recording, the job missed its 1 ms deadline by about **21.695 ms**. The workload deliberately waited 20 ms; that context comes from the test code, not a causal inference from the trace.
3. Press **Tab**, then **Enter** to open an exact source record. Press **Esc** to return to the summary or **`3`** for the CPU/thread timeline. Use a terminal at least 120 columns by 30 rows for the side-by-side inspector.

`incident-Demo01` is a platform walkthrough. Both demos are existing QNX recordings, imported automatically and without duplicates. The recorder does not start automatically. Use **`q`**, then `shutdown` in the guest shell to stop the VM safely.

## Why QNX

| QNX technology | What IRIS uses it for | Where to verify |
|---|---|---|
| Instrumented kernel and `tracelogger` | A bounded recorder collects SAT activity around manual or abnormal-exit triggers and seals the native trace with a checksum. | [Recorder](src/recorder/main.cpp), [bundle sealing](src/recorder/spool.cpp) |
| `libtraceparser` | Native events are decoded with source record IDs and timestamp quality preserved. The core reconstructs scheduling, IPC, and explicit job deadlines. | [SAT parser](src/parser/native.cpp), [reconstruction](src/core/reconstruction.cpp), [deadline workload](workloads/deadline/main.cpp) |
| Native message passing | The dashboard and CLI use a local `iris.analysis` service using `MsgSend`, `MsgReceive`, and `MsgReply`, with peer credential checks and bounded waits. | [Native service](src/daemon/service.cpp), [IPC recovery test](lab/qnx/test-tui-ipc.exp) |
| QNX SDP and instrumented VM image | The QNX toolchain builds IRIS and `mkqnximage` packages it for a network-disabled QEMU guest. | [Cross-build](lab/qnx/build-probes.sh), [image build](lab/qnx/build-vm.sh) |

## What is validated

The QNX lab tests exercise capture, import, report generation, evidence navigation, daemon recovery, and verified SQLite backup/restore. **IRIS is a lab-validated MVP, not a production or safety-certified recorder.** QEMU results do not establish worst-case latency or power-loss resilience on real hardware. Some native IPC edges cannot be correlated, and event offsets are not aligned to the recorder's wall clock. The rules and reports work offline without an LLM.

- [Judge quickstart and expected results](docs/runbooks/judge-quickstart.md)
- [Devpost draft, video outline, and submission checklist](docs/HACKATHON.md)
- [Validation history](docs/CONTEXT.md) and [production checklist](docs/TASKS.md)
- [Architecture notes](docs/ARCHITECTURE.md), [data contracts](contracts/), and [operator runbooks](docs/runbooks/)

IRIS source is licensed under [Apache-2.0](LICENSE). The QNX SDP, target libraries and guest images are obtained or built separately under applicable QNX terms; do not publish those files or license credentials with the submission.
