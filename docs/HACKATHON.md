# QNX Global Hackathon submission draft

**Project:** IRIS | Incident Reconstruction & Inspection System  
**Category:** Developer Tooling & Host Tools  
**Repository:** [github.com/nietzbyte/qnx-iris](https://github.com/nietzbyte/qnx-iris)  
**Testing:** [Build and test IRIS on QNX 8.0](runbooks/judge-quickstart.md)  
**Deadline:** December 15, 2026, 2:00 p.m. Eastern (19:00 UTC). The [official rules](https://qnx.devpost.com/rules) take precedence.

## Devpost description

When a process stops or misses a deadline on a QNX device, a timestamp and an error message rarely explain what led up to it. IRIS gives embedded engineers a way to investigate from the kernel trace. Its recorder captures activity around a manual trigger or abnormal process exit. The dashboard shows the incident in plain English, distinguishes observations from possible explanations, and links findings to the exact source records. Engineers can review CPU scheduling and native IPC, compare job markers against an explicit deadline, and export an offline report without a cloud service or an LLM.

IRIS runs in QNX 8.0.0 x86_64 under QEMU. It uses the instrumented kernel and `tracelogger` to capture SAT activity, `libtraceparser` to decode it, and native message passing to serve incident data to the dashboard and CLI. The report and UI preserve evidence IDs and flag where timing coverage is unknown. See the [source map](../README.md#why-qnx) and the [build and testing guide](runbooks/judge-quickstart.md) for reproducible evidence of QNX use.

The demo follows two jobs in a controlled QNX workload: one finishes on time, while the other deliberately waits past its deadline. The bundled trace records the second job finishing 21.695 ms late. The trace proves the timing difference; the test code explains the deliberate delay. For teams diagnosing timing regressions in robotics or other embedded systems, this provides a direct path from a symptom to evidence for review. It is a lab-validated developer tool, not a safety-certified or hardware-validated production recorder.

The repository history records the QNX platform scaffold, recorder, reconstruction, and native dashboard/IPC work during the submission period (November 28 through December 1, 2026). Include the later deadline demo, evidence navigation, and recovery work in the submission only once those changes are visible on the public repository revision being judged.

## Video outline

Record an English demo of approximately **2 minutes 30 seconds**. Use a locally built QNX guest and show `uname -a` briefly. Use your own narration or captions, and omit music, logos, or other third-party material you are not authorized to use.

| Time | What to show |
|---|---|
| 0:00-0:25 | State the problem. Show IRIS running on QNX 8.0.0 x86_64 under QEMU. |
| 0:25-1:05 | Open `incident-Demo02`. Explain the 1 ms deadline, measured lateness, and controlled wait. |
| 1:05-1:45 | Press Tab and Enter to open the source event, then show the Activity Timeline and its gap legend. |
| 1:45-2:15 | Show a native CLI query and the report. Explain how SAT and local IPC connect the evidence to the dashboard. |
| 2:15-2:30 | State the target users and scope. End with the public repository and reproduction guide. |

## Before submitting

- [x] Public repository URL and Apache-2.0 detection verified on GitHub.
- [x] English project description, judge instructions, QNX evidence map, and video outline prepared in the working tree.
- [ ] Publish the complete judged revision, including every source file and demo fixture. Verify the English instructions and license from a logged-out browser and a fresh clone of that exact revision. Keep it accessible through the judging period.
- [ ] Confirm ownership and redistribution rights for included assets, especially legacy binaries under `lab/qnx/prebuilt/` (not used by the build). Do not publish SDK files, guest images, credentials, or unreviewed captures. Confirm entrant eligibility, license terms, and any prior sponsor support against the official rules.
- [ ] Upload the finished English video as **Public** on YouTube, confirm its runtime is under three minutes, and verify it in a logged-out browser. A storyboard or unlisted link does not satisfy the public video requirement.
- [ ] Register on Devpost, select **Developer Tooling & Host Tools** as the single category, add the repository URL, public video URL and English description, and submit before the deadline. Optional tutorial entries require a separate URL in the designated field.
