"""Host integration tests: python3 integration.py /path/to/irisctl /path/to/iris."""

import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import sqlite3
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from contextlib import closing


TIMEOUT = 8
INCIDENT = "incident-000001"
SECOND = "incident-000002"
MISSING = "incident-999999"
SHA = "ab" * 32
# Exercise exact int64 timestamps, not just values that fit in a JSON double.
START = 2**53 + 1
MANIFEST = {"incident_id": INCIDENT, "schema_version": 1, "manual_signals": 1,
            "note": 'synthetic "trace"'}

# A populated v2 database exercises read-only compatibility without a native parser.
SCHEMA = """
PRAGMA foreign_keys=ON;
CREATE TABLE incidents(id TEXT PRIMARY KEY, sha256 TEXT NOT NULL, manifest TEXT NOT NULL,
  artifact_path TEXT NOT NULL, parser_version INTEGER NOT NULL, revision INTEGER NOT NULL);
CREATE TABLE events(incident TEXT NOT NULL REFERENCES incidents(id), record_index INTEGER NOT NULL,
  ts_ns INTEGER, cpu INTEGER NOT NULL, type TEXT NOT NULL, state TEXT, pid INTEGER, tid INTEGER,
  process_instance INTEGER, thread_instance INTEGER, native_key INTEGER, correlation TEXT,
  native_header INTEGER NOT NULL, low_cycles INTEGER NOT NULL,
  peer_pid INTEGER, native_scope TEXT, PRIMARY KEY(incident,record_index));
CREATE INDEX events_by_time ON events(incident,ts_ns,record_index);
CREATE TABLE evidence(incident TEXT NOT NULL, source INTEGER NOT NULL, endpoint INTEGER, kind TEXT NOT NULL,
  value TEXT NOT NULL, algorithm_version INTEGER NOT NULL,
  FOREIGN KEY(incident,source) REFERENCES events(incident,record_index),
  FOREIGN KEY(incident,endpoint) REFERENCES events(incident,record_index));
CREATE INDEX evidence_by_source ON evidence(incident,source,kind);
PRAGMA user_version=2;
"""


def seed(path):
    with closing(sqlite3.connect(path)) as db, db:
        db.executescript(SCHEMA)
        for incident, manifest, revision in (
            (SECOND, {"incident_id": SECOND, "child_exit": {"kind": "abnormal_exit"}}, 1),
            (INCIDENT, MANIFEST, 3),
        ):
            db.execute("INSERT INTO incidents VALUES (?, ?, ?, ?, 1, ?)",
                       (incident, SHA, json.dumps(manifest), "/synthetic/trace.kev", revision))

        def event(seq, offset, kind, cpu=0, pid=None, tid=None, state=None,
                  correlation=None, incident=INCIDENT, peer=None, scope=None):
            ts = None if offset is None else START + offset
            db.execute("INSERT INTO events VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                       (incident, seq, ts, cpu, kind, state, pid, tid, pid, tid,
                        17 if correlation else None, correlation, 42, seq, peer, scope))

        event(1, None, "CLOCK")
        event(2, 0, "THREAD_STATE", 0, 7, 1, "RUNNING")
        event(3, None, "BUFFER")
        event(4, 0, "THREAD_STATE", 1, 8, 2, "READY")
        event(5, 10, "THREAD_STATE", 0, 7, 1, "BLOCKED")
        event(6, 12, "IPC_SEND", 0, 7, 1, correlation="msg-1")
        event(7, 15, "IPC_RECEIVE", 1, 8, 2, correlation="msg-1")
        event(8, 17, "IPC_REPLY", 1, 8, 2, correlation="msg-1")
        event(9, 20, "TRACE_GAP", 1)
        event(10, 30, "IPC_PULSE", 1, 8, 2)
        event(11, 35, "IPC_SEND", 1, 8, 2, peer=99, scope="rcvid")
        event(12, 40, "THREAD_EXIT", 0, 7, 1)
        db.executemany("INSERT INTO evidence VALUES (?, ?, ?, ?, ?, 1)", (
            (INCIDENT, 2, 5, "schedule", "RUNNING"),
            (INCIDENT, 5, None, "schedule", "UNKNOWN"),
            (INCIDENT, 6, 7, "ipc_request", "matched"),
            (INCIDENT, 7, 8, "ipc_reply", "matched"),
            (INCIDENT, 10, None, "ipc", "pulse"),
            (INCIDENT, 11, None, "ipc", "incomplete"),
        ))
        for seq in range(1, 67):
            event(seq, seq, "CLOCK", incident=SECOND)


class FixtureTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.db = self.root / "analysis fixture.db"
        self.missing_db = self.root / "missing.db"
        seed(self.db)

    def command(self, binary, *args, code=0):
        result = subprocess.run([binary, *args], stdin=subprocess.DEVNULL,
                                capture_output=True, text=True, timeout=TIMEOUT)
        self.assertEqual(result.returncode, code, result)
        if code:
            self.assertEqual(result.stdout, "", result)
            self.assertTrue(result.stderr, result)
        else:
            self.assertEqual(result.stderr, "", result)
        return result


class CliTest(FixtureTest):
    def query(self, *args):
        return json.loads(self.command(IRISCTL, "--db", self.db, *args).stdout)

    def test_verified_backup_and_restore_with_live_wal(self):
        save = self.root / "backup with spaces.sqlite3"
        restored = self.root / "restored.sqlite3"
        with closing(sqlite3.connect(self.db)) as writer:
            writer.execute("PRAGMA journal_mode=WAL")
            writer.execute("PRAGMA wal_autocheckpoint=0")
            writer.execute("UPDATE incidents SET revision=9 WHERE id=?", (INCIDENT,))
            writer.commit()
            expected = self.query("incidents", "show", INCIDENT)
            writer.execute("UPDATE incidents SET revision=10 WHERE id=?", (INCIDENT,))
            self.assertEqual(json.loads(self.command(IRISCTL, "--db", self.db, "database", "backup", save).stdout),
                             {"verified": True})
            self.assertEqual(save.stat().st_mode & 0o777, 0o600)
            self.command(IRISCTL, "--db", save, "database", "backup", restored)
            self.assertEqual(json.loads(self.command(IRISCTL, "--db", restored, "incidents", "show", INCIDENT).stdout),
                             expected)
            self.assertEqual(expected["revision"], 9)
            for name in (save, self.db, self.root / "dangling", self.root / "stale"):
                if name.name == "dangling":
                    name.symlink_to(self.missing_db)
                if name.name == "stale":
                    Path(str(name) + "-wal").touch()
                self.command(IRISCTL, "--db", self.db, "database", "backup", name, code=5)
            self.assertFalse(self.missing_db.exists())
            self.assertFalse(list(self.root.glob(".iris-backup-*")))

    def test_backup_rejects_inconsistent_database_without_publishing(self):
        output = self.root / "rejected.sqlite3"
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("INSERT INTO evidence VALUES (?, 9999, NULL, 'schedule', 'UNKNOWN', 1)", (INCIDENT,))
        self.command(IRISCTL, "--db", self.db, "database", "backup", output, code=5)
        self.assertFalse(output.exists())
        self.assertFalse(list(self.root.glob(".iris-backup-*")))

    def test_status_and_incidents(self):
        self.assertEqual(self.query("status", "--json"),
                         {"schema_version": 1, "state": "offline", "incidents": 2})
        first = self.query("incidents", "list", "--limit", "1")
        self.assertEqual(first, {"rows": [{"id": INCIDENT, "trigger": "manual",
                                          "sha256": SHA, "revision": 3, "scenario": None}],
                                 "next": {"after_id": INCIDENT}})
        second = self.query("incidents", "list", "--limit", "1", "--after-id",
                            first["next"]["after_id"])
        self.assertEqual(second, {"rows": [{"id": SECOND, "trigger": "abnormal_exit",
                                           "sha256": SHA, "revision": 1, "scenario": None}], "next": None})
        self.assertEqual(self.query("incidents", "list", "--after-id", SECOND),
                         {"rows": [], "next": None})
        self.assertEqual(self.query("incidents", "show", INCIDENT),
                         {"id": INCIDENT, "sha256": SHA, "revision": 3, "manifest": MANIFEST,
                          "first_ns": START, "last_ns": START + 40})

    def test_event_keyset_nulls_and_timestamp_ties(self):
        cursor = []
        order = [1, 3, 2, 4, *range(5, 13)]
        times = [None, None, *[START + n for n in (0, 0, 10, 12, 15, 17, 20, 30, 35, 40)]]
        for index, (seq, ts) in enumerate(zip(order, times)):
            with self.subTest(seq=seq, ts=ts):
                page = self.query("events", INCIDENT, "--limit", "1", *cursor)
                row, = page["rows"]
                self.assertEqual((row["seq"], row["ts_ns"], row["event_id"], row["record_index"],
                                  row["sha256"], row["native_header"], row["parser_version"]),
                                 (seq, ts, f"{INCIDENT}:{seq}", seq, SHA, 42, 1))
                if ts is None:
                    self.assertEqual(row["quality"], "uncalibrated")
                    self.assertIsNone(row["pid"])
                if index == len(order) - 1:
                    self.assertIsNone(page["next"])
                else:
                    after = page["next"]
                    self.assertEqual(after, {"after_ts": -1 if ts is None else ts, "after_seq": seq})
                    cursor = ["--after-ts", str(after["after_ts"]), "--after-seq", str(after["after_seq"])]

    def test_limit_boundary_and_empty_result(self):
        page = self.query("events", SECOND, "--limit", "64")
        self.assertEqual([row["seq"] for row in page["rows"]], list(range(1, 65)))
        self.assertEqual(page["next"], {"after_ts": START + 64, "after_seq": 64})
        tail = self.query("events", SECOND, "--after-ts", str(page["next"]["after_ts"]),
                          "--after-seq", str(page["next"]["after_seq"]))
        self.assertEqual([row["seq"] for row in tail["rows"]], [65, 66])
        self.assertIsNone(tail["next"])
        self.assertEqual(self.query("events", INCIDENT, "--pid", "99"), {"rows": [], "next": None})

    def test_timeline_filters_preserve_gap(self):
        filters = ["--from", str(START), "--to", str(START + 20), "--cpu", "0",
                   "--pid", "7", "--tid", "1", "--type", "THREAD_STATE"]
        raw = self.query("events", INCIDENT, *filters)
        self.assertEqual([(r["seq"], r["state"], r["end_ns"]) for r in raw["rows"]],
                         [(2, "RUNNING", None), (5, "BLOCKED", None)])
        timeline = self.query("timeline", INCIDENT, *filters)
        self.assertEqual([(r["seq"], r["type"], r["state"], r["end_ns"], r["quality"])
                          for r in timeline["rows"]],
                         [(2, "THREAD_STATE", "RUNNING", START + 10, "RUNNING"),
                          (5, "THREAD_STATE", "UNKNOWN", None, "UNKNOWN"),
                          (9, "TRACE_GAP", None, None, "gap")])
        self.assertIsNone(timeline["next"])

    def test_ipc_evidence(self):
        page = self.query("ipc", INCIDENT)
        self.assertEqual([(r["type"], r["quality"], r["endpoint"], r["latency_ns"],
                           r["algorithm_version"]) for r in page["rows"]],
                         [("IPC_SEND", "matched", 7, 3, 1), ("IPC_RECEIVE", "matched", 8, 2, 1),
                          ("IPC_REPLY", "observed", None, None, None), ("IPC_PULSE", "pulse", None, None, 1),
                          ("IPC_SEND", "incomplete", None, None, 1)])
        self.assertEqual(page["rows"][0]["correlation_id"], "msg-1")
        self.assertEqual(page["rows"][0]["end_ns"], START + 15)
        self.assertEqual(page["rows"][4]["peer_pid"], 99)
        self.assertEqual(page["rows"][4]["native_scope"], "rcvid")
        self.assertIsNone(page["rows"][0]["peer_pid"])
        self.assertIsNone(page["rows"][0]["native_scope"])
        self.assertIsNone(page["next"])

    def test_deadline_fields_by_database_version(self):
        fields = ("task_id", "job_id", "relative_deadline_ns", "deadline")
        for version in (2, 1):
            if version == 1:
                with closing(sqlite3.connect(self.db)) as db, db:
                    db.executescript("ALTER TABLE events DROP COLUMN peer_pid;"
                                     "ALTER TABLE events DROP COLUMN native_scope; PRAGMA user_version=1;")
            row = self.query("events", INCIDENT, "--limit", "1")["rows"][0]
            self.assertEqual([row[k] for k in fields], [None] * 4)
            self.assertEqual(row["parser_version"], 1)

    def test_deadline_evidence(self):
        finding = {"lateness_ns": 10}
        with closing(sqlite3.connect(self.db)) as db, db:
            db.executescript("ALTER TABLE events ADD COLUMN task_id INTEGER;"
                             "ALTER TABLE events ADD COLUMN job_id INTEGER;"
                             "ALTER TABLE events ADD COLUMN relative_deadline_ns INTEGER; PRAGMA user_version=3;")
            db.execute("UPDATE incidents SET parser_version=2 WHERE id=?", (SECOND,))
            db.execute("UPDATE events SET type='TASK_RELEASE',task_id=0,job_id=3,relative_deadline_ns=? "
                       "WHERE incident=? AND record_index=1", (START, SECOND))
            db.execute("UPDATE events SET type='TASK_COMPLETE',task_id=0,job_id=3,ts_ns=? "
                       "WHERE incident=? AND record_index=2", (2 * START + 11, SECOND))
            db.execute("INSERT INTO evidence VALUES (?,1,2,'deadline',?,1)", (SECOND, json.dumps(finding)))
        row, = self.query("events", SECOND, "--type", "TASK_RELEASE")["rows"]
        self.assertEqual([row[k] for k in ("task_id", "job_id", "relative_deadline_ns", "deadline")],
                         [0, 3, START, finding])
        self.assertEqual((row["parser_version"], row["quality"], row["endpoint"], row["algorithm_version"]),
                         (2, "observed", 2, 1))

    def test_report_formats_and_provenance(self):
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("UPDATE incidents SET manifest=json_set(manifest,'$.drop_markers',2) WHERE id=?", (INCIDENT,))
            db.execute("UPDATE events SET ts_ns=? WHERE incident=? AND record_index=8", (START + 5000012, INCIDENT))
            db.execute("UPDATE events SET ts_ns=? WHERE incident=? AND record_index=12", (START + 5000000, INCIDENT))
            db.execute("INSERT INTO evidence VALUES (?,4,12,'schedule','READY',1)", (INCIDENT,))
            db.executemany("INSERT INTO evidence VALUES (?,?,?, 'deadline',?,1)", (
                (INCIDENT, 1, None, '{"status":"indeterminate"}'),
                (INCIDENT, 8, 12, '{"status":"late","absolute_deadline_ns":9007199254740993,"lateness_ns":1}'),
                (INCIDENT, 10, 12, '{"status":"open_violation","absolute_deadline_ns":9007199254740994}'),
                (INCIDENT, 11, 12, '{"status":"on_time","lateness_ns":0}'),
            ))
        args = ("--db", self.db, "report", INCIDENT)
        raw = self.command(IRISCTL, *args).stdout
        self.assertEqual(raw, self.command(IRISCTL, *args, "--format", "json").stdout)
        report = json.loads(raw)
        self.assertEqual((report["schema_version"], report["rules_version"], report["analysis_revision"],
                          report["parser_version"], report["artifact_sha256"]), (1, 1, 3, 1, SHA))
        self.assertEqual(report["capture"]["first_sat_ns"], str(START))
        self.assertEqual(report["capture"]["trace_gaps"], 1)
        self.assertEqual(report["finding_counts"], {"deadline_indeterminate": 1, "deadline_violation": 2,
                         "ipc_delay": 1, "ready_delay": 1, "recorder_drop": 1, "trace_gap": 1})
        rows = {row["id"]: row for row in report["findings"]}
        self.assertEqual(rows[f"{INCIDENT}:ipc_delay:6"]["evidence_ids"], [f"{INCIDENT}:{i}" for i in (6, 7, 8)])
        self.assertEqual(rows[f"{INCIDENT}:ready_delay:4"]["classification"], "inference")
        self.assertEqual(rows[f"{INCIDENT}:deadline_indeterminate:1"]["classification"], "unknown")
        self.assertEqual(rows[f"{INCIDENT}:deadline_violation:8"]["details"]["absolute_deadline_ns"], str(START))
        self.assertIsNone(rows[f"{INCIDENT}:deadline_violation:10"]["details"]["lateness_ns"])
        self.assertEqual(rows[f"{INCIDENT}:recorder_drop:-1"]["evidence_ids"], [f"{INCIDENT}:manifest#/drop_markers"])
        self.assertEqual(report["timeline"][0]["event_id"], f"{INCIDENT}:9")
        markdown_args = (*args, "--format", "markdown")
        md = self.command(IRISCTL, *markdown_args).stdout
        self.assertEqual(md, self.command(IRISCTL, *markdown_args).stdout)
        self.assertIn("## Timeline highlights", md)
        self.assertIn("### inference:", md)
        self.assertTrue(all(row_id in md for row_id in rows))
        crash = self.query("report", SECOND)["findings"]
        self.assertEqual(len(crash), 1)
        self.assertEqual(crash[0]["evidence_ids"], [f"{SECOND}:manifest#/child_exit"])

    def test_report_empty_and_sample_limits(self):
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("DELETE FROM events WHERE incident=?", (SECOND,))
            db.execute("UPDATE incidents SET manifest='{}' WHERE id=?", (SECOND,))
        report = self.query("report", SECOND)
        self.assertEqual((report["findings"], report["finding_counts"], report["timeline"]), ([], {}, []))
        self.assertIsNone(report["capture"]["first_sat_ns"])
        with closing(sqlite3.connect(self.db)) as db, db:
            db.executemany("INSERT INTO events(incident,record_index,ts_ns,cpu,type,native_header,low_cycles) "
                           "VALUES (?,?,?,0,'TRACE_GAP',0,0)", ((SECOND, i, i) for i in range(1, 23)))
        report = self.query("report", SECOND)
        self.assertEqual(report["finding_counts"], {"trace_gap": 22})
        self.assertEqual([f["evidence_ids"][0] for f in report["findings"]], [f"{SECOND}:{i}" for i in range(1, 21)])
        self.assertEqual(len(report["timeline"]), 20)
        self.command(IRISCTL, "--db", self.db, "report", MISSING, code=5)
        self.command(IRISCTL, "report", INCIDENT, code=2)
        self.command(IRISCTL, "--db", self.db, "report", INCIDENT, "--format", "xml", code=2)

    def test_usage_errors(self):
        self.assertIn("usage:", self.command(IRISCTL, "--help").stdout)
        for args in ((), ("unknown",), ("--db",), ("incidents", "show"), ("status", "--limit", "1"),
                     ("status", "--json", "--json"), ("incidents", "list", "--limit", "0"),
                     ("incidents", "list", "--limit", "65"), ("events", INCIDENT, "--limit", "65"),
                     ("events", INCIDENT, "--after-ts", "0"), ("events", INCIDENT, "--after-seq", "1"),
                     ("events", INCIDENT, "--cpu", "-1"), ("events", INCIDENT, "--from", str(2**63)),
                     ("events", INCIDENT, "--from", "2", "--to", "1"), ("bundle", "import", "bundle")):
            with self.subTest(args=args):
                self.assertIn("usage:", self.command(IRISCTL, *args, code=2).stderr)
        self.command(IRISCTL, "--db", self.db, "events", INCIDENT, "--type", "bad/value", code=2)

    def test_missing_and_unavailable_sources(self):
        for args in (("incidents", "show", MISSING), ("events", MISSING),
                     ("timeline", MISSING), ("ipc", MISSING)):
            with self.subTest(args=args):
                result = self.command(IRISCTL, "--db", self.db, *args, code=5)
                self.assertIn("incident not found", result.stderr)
        self.command(IRISCTL, "--db", self.missing_db, "status", code=5)
        self.assertFalse(self.missing_db.exists())
        unsupported = self.root / "unsupported.db"
        with closing(sqlite3.connect(unsupported)) as db:
            db.execute("PRAGMA user_version=4")
        result = self.command(IRISCTL, "--db", unsupported, "status", code=5)
        self.assertIn("unsupported analysis database version", result.stderr)
        if not sys.platform.startswith("qnx"):
            for args in (("status",), ("--offline", self.root, "status"),
                         ("--db", self.db, "bundle", "import", self.root)):
                with self.subTest(args=args):
                    self.assertIn("requires QNX", self.command(IRISCTL, *args, code=3).stderr)


class VT100:
    """Track the ASCII cells ncurses updates on this monochrome terminal."""

    token = re.compile(rb"\x1b(?:\[[0-?]*[ -/]*[@-~]|[ -/]+[0-~]|[^\[ -/])|[^\x1b]")

    def __init__(self, rows, cols):
        self.cells = [[" "] * cols for _ in range(rows)]
        self.rows, self.cols = rows, cols
        self.y = self.x = 0
        self.top, self.bottom = 0, rows - 1
        self.pending = b""

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)

    def feed(self, data):
        data = self.pending + data
        pos = 0
        while pos < len(data):
            match = self.token.match(data, pos)
            if not match:
                break  # A read can end halfway through an escape sequence.
            pos = match.end()
            token = match[0]
            if token.startswith(b"\x1b["):
                params = token[2:-1]
                if params and not re.fullmatch(rb"[0-9;]+", params):
                    continue  # Private modes and character attributes don't affect the cells.
                a, b, *_ = [int(n or b"0") for n in params.split(b";")] + [0]
                op = token[-1:]
                if op in (b"H", b"f"):
                    self.y, self.x = (a or 1) - 1, (b or 1) - 1
                elif op == b"A":
                    self.y -= a or 1
                elif op == b"B":
                    self.y += a or 1
                elif op == b"C":
                    self.x += a or 1
                elif op == b"D":
                    self.x -= a or 1
                elif op == b"G":
                    self.x = (a or 1) - 1
                elif op == b"X":
                    self.cells[self.y][self.x:min(self.cols, self.x + (a or 1))] = [" "] * min(a or 1, self.cols - self.x)
                elif op == b"r":
                    self.top, self.bottom = (a or 1) - 1, (b or self.rows) - 1
                    self.y = self.x = 0
                elif op == b"K":
                    self.erase_line(a)
                elif op == b"J":
                    self.erase_line(2 if a == 2 else a)
                    for i in range(self.rows):
                        if a == 2 or (a == 0 and i > self.y) or (a == 1 and i < self.y):
                            self.cells[i] = [" "] * self.cols
            elif token == b"\r":
                self.x = 0
            elif token in (b"\n", b"\x1bD"):
                if self.y == self.bottom:
                    self.cells.pop(self.top)
                    self.cells.insert(self.bottom, [" "] * self.cols)
                else:
                    self.y += 1
            elif token == b"\x1bM":
                if self.y == self.top:
                    self.cells.pop(self.bottom)
                    self.cells.insert(self.top, [" "] * self.cols)
                else:
                    self.y -= 1
            elif token == b"\b":
                self.x -= 1
            elif token == b"\t":
                self.x = (self.x // 8 + 1) * 8
            elif len(token) == 1 and 32 <= token[0] < 127:
                self.cells[self.y][self.x] = chr(token[0])
                self.x += 1
            self.y = min(self.rows - 1, max(0, self.y))
            self.x = min(self.cols - 1, max(0, self.x))
        self.pending = data[pos:]

    def erase_line(self, mode):
        start = self.x if mode == 0 else 0
        end = self.x + 1 if mode == 1 else self.cols
        self.cells[self.y][start:end] = [" "] * (end - start)


class TuiTest(FixtureTest):
    def start(self, *args, rows=32, cols=110):
        self.master, self.slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.original = termios.tcgetattr(self.slave)
        self.addCleanup(termios.tcsetattr, self.slave, termios.TCSANOW, self.original)
        self.set_size(rows, cols)
        env = dict(os.environ, TERM="vt100", LC_ALL="C")
        for key in ("LINES", "COLUMNS", "TERMINFO", "TERMINFO_DIRS"):
            env.pop(key, None)
        self.proc = subprocess.Popen([IRIS, *args], stdin=self.slave, stdout=self.slave,
                                     stderr=self.slave, env=env, start_new_session=True)
        self.addCleanup(self.reap)

    def reap(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=TIMEOUT)

    def set_size(self, rows, cols):
        self.screen = VT100(rows, cols)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def resize(self, rows, cols):
        self.set_size(rows, cols)
        # No controlling terminal is needed; explicitly deliver the resize notification.
        self.proc.send_signal(signal.SIGWINCH)

    def send(self, keys):
        os.write(self.master, keys)

    def read_output(self):
        if select.select([self.master], [], [], 0.05)[0]:
            try:
                self.screen.feed(os.read(self.master, 65536))
            except OSError as exc:
                if exc.errno != errno.EIO or self.proc.poll() is None:
                    raise

    def wait_screen(self, *texts):
        deadline = time.monotonic() + TIMEOUT
        while time.monotonic() < deadline:
            text = self.screen.text()
            normalized = re.sub(r" +", " ", text)
            if all(re.sub(r" +", " ", expected) in normalized for expected in texts):
                return text
            if self.proc.poll() is not None:
                break
            self.read_output()
        self.fail(f"Expected {texts!r}; iris exit={self.proc.poll()}\n{self.screen.text()}")

    def assert_restored(self):
        # endwin() can block writing terminal reset/padding until the master drains.
        deadline = time.monotonic() + TIMEOUT
        while self.proc.poll() is None and time.monotonic() < deadline:
            self.read_output()
        self.assertEqual(self.proc.poll(), 0, self.screen.text())
        restored = termios.tcgetattr(self.slave)
        original = self.original[:]
        # Darwin sets PENDIN on the switch back to canonical input. It is tty
        # input bookkeeping, not a mode the application can restore.
        if sys.platform == "darwin":
            pending = getattr(termios, "PENDIN", 0)
            restored[3] &= ~pending
            original[3] &= ~pending
        self.assertEqual(restored, original)

    def test_monochrome_resize_navigation_and_restore(self):
        self.start("--db", self.db, rows=18, cols=70)
        self.wait_screen("Resize terminal to at least 64x20")
        self.assertFalse(termios.tcgetattr(self.slave)[3] & (termios.ECHO | termios.ICANON))
        self.resize(20, 64)
        self.wait_screen("IRIS | Database", "State: offline", "Incidents: 2", "[Enter] Browse incidents")
        self.send(b"\r")
        self.wait_screen("Enter read summary", f"> {INCIDENT}", "Row 1/2")
        self.resize(32, 110)
        self.send(b"?")
        self.wait_screen("Navigation", "Space: event playback")
        self.send(b"?3")
        self.wait_screen("Choose an incident to continue.", f"> {INCIDENT}", f"{SECOND}  abnormal_exit")
        self.send(b"i")
        self.wait_screen("Incident evidence", "Manifest:", "synthetic")
        self.send(b"2")
        self.wait_screen(f"> {INCIDENT}", "Row 1/2")
        self.send(b"\r")
        self.wait_screen("Incident reconstruction", "What happened", "No wall-clock time was recorded",
                         "Root cause not established")
        self.send(b"\r")
        self.wait_screen("Timeline / scheduling", f"Window (ns): {START} .. {START + 40}",
                         "CPU 0", "7/1#1", "TRACE_GAP", "Row 1/5")
        self.send(b"]\r")
        self.wait_screen("Event evidence", "event_id: " + INCIDENT + ":4", "state: READY", "Row 2/5")
        self.send(b"\rv")
        self.wait_screen("Timeline / raw events", "> -  CLOCK", "Row 1/12")
        self.send(b"v")
        self.wait_screen("Timeline / scheduling", "Row 1/5")
        self.send(b"=")
        self.wait_screen(f"Window (ns): {START} .. {START + 20}", "Row 1/4")
        self.send(b"g")
        self.wait_screen(f"Window (ns): {START} .. {START + 40}", "Row 1/5")
        self.send(b"/pid=7\r")
        self.wait_screen("Filter: pid=7", "Row 1/4", "TRACE_GAP")
        self.send(b"fTRACE_GAP\r")
        self.wait_screen("Match on this page", f"> {START + 20}  TRACE_GAP")
        self.send(b"g")
        self.wait_screen("Row 1/4", f"> {START}  THREAD_STATE")
        self.send(b" ")
        self.wait_screen("Paused", "Row 4/4", f"> {START + 40}  THREAD_EXIT")
        self.send(b"4")
        self.wait_screen("LATENCY (ns)", "IPC_SEND", "matched  3  7", "Row 1/1")
        self.send(b"\r")
        self.wait_screen("correlation_id: msg-1", "latency_ns: 3", "endpoint: 7")
        self.send(b"\x1b")
        self.wait_screen("LATENCY (ns)", "Enter evidence")
        self.send(b"\x1b")
        self.wait_screen("i details")
        self.send(b"q")
        self.assert_restored()

    def test_unavailable_database_and_signal_restore(self):
        self.start("--db", self.missing_db)
        self.wait_screen("Unavailable:", "(r retries)")
        self.assertFalse(self.missing_db.exists())
        self.proc.send_signal(signal.SIGTERM)
        self.assert_restored()

    def test_timeline_dashboard_ruler_and_live_inspector(self):
        self.start("--db", self.db, rows=30, cols=120)
        self.wait_screen("Browse incidents")
        self.send(b"\r")
        self.wait_screen(f"> {INCIDENT}")
        self.send(b"\r")
        self.wait_screen("Incident reconstruction")
        self.send(b"\r")
        grid = self.wait_screen("ACTIVITY TIMELINE", "Elapsed in view", "+0ns", "+40ns",
                                "EVENT STREAM", "EVENT INSPECTOR", "THREAD_STATE #2", "State: RUNNING", "w page/full")
        golden = Path(__file__).with_name("timeline-120x30.txt").read_text().splitlines()
        self.assertEqual(grid.split("\n"), golden, grid)
        headers = next(line for line in grid.splitlines() if "EVENT STREAM" in line)
        self.assertIn("| EVENT INSPECTOR", headers.replace("|  ", "| "))
        self.assertIn("CPU 0", grid)
        self.send(b"]")
        self.wait_screen("THREAD_STATE #4", "CPU 1 | PID/TID 8/2", "State: READY", "In view: +0ns", f"SAT time: {START} ns")
        self.send(b"\r")
        self.wait_screen("Event evidence", "event_id: " + INCIDENT + ":4")
        self.send(b"q")
        self.assert_restored()

    def test_timeline_fits_paginated_events_and_preserves_gaps(self):
        offsets = [10 * index for index in range(39)] + [5_700_000_000]
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("DELETE FROM evidence WHERE incident=?", (INCIDENT,))
            db.execute("DELETE FROM events WHERE incident=?", (INCIDENT,))
            db.executemany("INSERT INTO events(incident,record_index,ts_ns,cpu,type,state,pid,tid,"
                           "process_instance,thread_instance,native_header,low_cycles) "
                           "VALUES (?, ?, ?, 0, ?, 'RUNNING', 7, 1, 1, 1, 42, ?)", (
                (INCIDENT, index, START + offset, "TRACE_GAP" if index == 12 else "THREAD_STATE", index)
                for index, offset in enumerate(offsets)
            ))
            db.executemany("INSERT INTO evidence VALUES (?, ?, ?, 'schedule', 'RUNNING', 1)", (
                (INCIDENT, index, index + 1) for index in range(len(offsets) - 2) if index != 12
            ))
        self.start("--db", self.db)
        self.wait_screen("Browse incidents")
        self.send(b"\r")
        self.wait_screen(f"> {INCIDENT}")
        self.send(b"\r")
        self.wait_screen("Incident reconstruction")
        self.send(b"\r")
        page = self.wait_screen(f"Page window (ns): {START} .. {START + 310}", "Row 1/32 | More pages")
        lane = next(line.split()[-1] for line in page.splitlines() if line.startswith("CPU 0"))
        self.assertGreater(lane.count("R"), lane.count("?"))
        gap_col = 120 * (len(lane) - 1) // 310
        self.assertEqual(lane[gap_col], "!")          # Explicit gap inside page.
        self.assertEqual(lane[-1], "?")              # Uncertain page boundary.

        self.send(b"w")
        full = self.wait_screen(f"Window (ns): {START} .. {START + offsets[-1]}", "CPU 0 !" + "?" * (len(lane) - 1))
        self.assertEqual(set(next(line.split()[-1] for line in full.splitlines() if line.startswith("CPU 0"))), {"!", "?"})
        self.send(b"w")
        self.wait_screen(f"Page window (ns): {START} .. {START + 310}")
        self.send(b"+")
        self.wait_screen(f"Window (ns): {START} .. {START + 155}")
        self.send(b"g")
        self.wait_screen(f"Page window (ns): {START} .. {START + 310}")
        self.send(b"]" * 32)  # VT100 has no dedicated Page Down key.
        self.wait_screen(f"Page window (ns): {START + 320} .. {START + offsets[-1]}", "Row 1/8 | Last page")
        self.send(b"q")
        self.assert_restored()

    def test_timeline_single_timestamp_does_not_draw_a_range(self):
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("DELETE FROM evidence WHERE incident=?", (INCIDENT,))
            db.execute("DELETE FROM events WHERE incident=? AND record_index<>5", (INCIDENT,))
            db.execute("UPDATE events SET state='NANOSLEEP' WHERE incident=?", (INCIDENT,))
        self.start("--db", self.db, rows=20, cols=64)
        self.wait_screen("Browse incidents")
        self.send(b"\r")
        self.wait_screen(f"> {INCIDENT}")
        self.send(b"\r")
        self.wait_screen("Incident reconstruction")
        self.send(b"\r")
        grid = self.wait_screen(f"Single timestamp (ns): {START + 10} (no duration)",
                                "NANOSLEEP", "Row 1/1 | Last page")
        lane = next(line for line in grid.splitlines() if line.startswith("7/1#1"))
        self.assertEqual(lane.split(), ["7/1#1", "B"])
        self.send(b"q")
        self.assert_restored()

    def test_compact_ipc_keeps_evidence_accessible(self):
        self.start("--db", self.db, rows=20, cols=64)
        self.wait_screen("Browse incidents")
        self.send(b"4")
        self.wait_screen("Choose an incident to continue.", f"> {INCIDENT}")
        self.send(b"\r")
        grid = self.wait_screen("QUALITY", "IPC_SEND", "matched", "Enter evidence")
        header = next(line for line in grid.splitlines() if "SAT TIME" in line)
        first_row = next(line for line in grid.splitlines() if "IPC_SEND" in line)
        self.assertEqual(header.index("QUALITY"), first_row.index("matched"))
        self.assertNotIn("LATENCY (ns)", header)
        self.send(b"\r")
        self.wait_screen("Event evidence", "latency_ns: 3", "endpoint: 7")
        self.send(b"q")
        self.assert_restored()

    def test_reconstruction_explains_crash_and_exact_elapsed_time(self):
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("DELETE FROM evidence WHERE incident=?", (INCIDENT,))
            db.execute("DELETE FROM events WHERE incident=?", (INCIDENT,))
            db.execute("DELETE FROM incidents WHERE id=?", (INCIDENT,))
            db.execute("UPDATE incidents SET manifest=? WHERE id=?", (json.dumps({
                "child_exit": {"kind": "abnormal_exit", "pid": 7, "signal": 9},
                "trigger_unix_seconds": 1735689600,
            }), SECOND))
            db.execute("UPDATE events SET type='PROCESS_EXIT', pid=7 WHERE incident=? AND record_index=51", (SECOND,))
        self.start("--db", self.db, rows=30, cols=90)
        self.wait_screen("Read what happened")
        self.send(b"\r")
        self.wait_screen("Incident reconstruction", "stopped unexpectedly (process 7, signal 9)",
                         "2025-01-01 00:00:00 UTC (device clock)", "Root cause not established",
                         "+50ns  Process 7 exited", SECOND + ":51", "check application and supervisor logs")
        self.send(b"\t\r")
        self.wait_screen("Source manifest", "Original capture metadata", "Manifest:")
        self.send(b"\x1b")
        self.wait_screen("Incident reconstruction", "Enter open evidence", "What happened", SECOND + ":51")
        self.send(b"\t\r")
        self.wait_screen("Source event", "Exact record linked from the summary", "event_id: " + SECOND + ":51")
        self.send(b"\x1b")
        self.wait_screen("Incident reconstruction", "Enter open evidence", SECOND + ":51")
        self.send(b"i")
        self.wait_screen("Incident evidence", "Manifest:")
        self.send(b"q")
        self.assert_restored()

    @unittest.skipIf(sys.platform.startswith("qnx"), "native service may be running on QNX")
    def test_unavailable_native_service(self):
        self.start()
        self.wait_screen("IRIS | Native", "Unavailable: native service requires QNX")
        self.send(b"q")
        self.assert_restored()

    def test_usage_and_noninteractive_terminal(self):
        self.assertIn("Usage:", self.command(IRIS, "--help").stdout)
        self.assertIn("Usage:", self.command(IRIS, "--db", code=2).stderr)
        self.assertIn("Usage:", self.command(IRIS, "--unknown", self.db, code=2).stderr)
        self.assertIn("interactive terminal", self.command(IRIS, "--db", self.db, code=2).stderr)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(f"usage: {sys.argv[0]} IRISCTL IRIS [unittest options]")
    IRISCTL, IRIS = (Path(arg).resolve() for arg in sys.argv[1:3])
    del sys.argv[1:3]
    unittest.main()
