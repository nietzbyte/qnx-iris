"""Check native deadline markers and their offline RCA report on the host."""
import json
import sys

release_page, complete_page, foreign_page, report = map(json.loads, sys.stdin)
release, complete, foreign = (page["rows"] for page in (release_page, complete_page, foreign_page))
assert [row["job_id"] for row in release] == [1, 2]
assert [row["job_id"] for row in complete] == [1, 2]
assert len(foreign) == 4
for row in foreign:
    assert row["type"] == "USER_MARKER"
    assert all(row[k] is None for k in ("task_id", "job_id", "relative_deadline_ns", "deadline"))
for r, c, budget in zip(release, complete, (5_000_000_000, 1_000_000)):
    assert (r["type"], c["type"]) == ("TASK_RELEASE", "TASK_COMPLETE")
    assert r["task_id"] == c["task_id"] == 42
    assert r["relative_deadline_ns"] == budget and c["relative_deadline_ns"] is None
    elapsed = c["ts_ns"] - r["ts_ns"]
    assert elapsed >= 0 and (elapsed > budget) == (r["job_id"] == 2)
    finding = r["deadline"]
    assert isinstance(finding, dict), finding
    assert finding["status"] == ("late" if elapsed > budget else "on_time"), finding
    absolute = r["ts_ns"] + budget
    lateness = max(0, c["ts_ns"] - absolute)
    for key, expected in (("absolute_deadline_ns", absolute), ("lateness_ns", lateness)):
        assert type(finding[key]) is int and finding[key] == expected, (key, finding, expected)
    assert r["endpoint"] == c["record_index"] and r["end_ns"] == c["ts_ns"]
    assert r["sha256"] == c["sha256"] and r["quality"] == c["quality"] == "observed"
    print(f'job={r["job_id"]} sources={r["event_id"]},{c["event_id"]} '
          f'status={finding["status"]} elapsed_ns={elapsed} '
          f'absolute_deadline_ns={absolute} lateness_ns={lateness}')

assert report["rules_version"] == report["analysis_revision"] == 1
assert report["parser_version"] == 2 and report["artifact_sha256"] == release[1]["sha256"]
assert report["finding_counts"]["deadline_violation"] == 1
late, = (f for f in report["findings"] if f["rule"] == "deadline_violation")
assert late["classification"] == "observed"
assert late["evidence_ids"] == [release[1]["event_id"], complete[1]["event_id"]]
assert late["details"]["lateness_ns"] == str(release[1]["deadline"]["lateness_ns"])
print(f'RCA report checked: {late["id"]}, lateness_ns={late["details"]["lateness_ns"]}')
