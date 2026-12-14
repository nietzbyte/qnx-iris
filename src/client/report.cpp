#include "report.hpp"
#include "../daemon/protocol.hpp"
#include <cerrno>

namespace iris::client {
using analysis::Statement;
using analysis::Number;

std::string render_report(analysis::Database &db, const std::string &incident, bool markdown, bool compact) {
    // One statement keeps metadata, findings and timeline on the same SQLite read snapshot.
    Statement report(db, R"sql(
WITH
  i AS (SELECT * FROM incidents WHERE id=?1),
  coverage AS (
    SELECT count(*) AS events, min(ts_ns) AS first, max(ts_ns) AS last,
           count(*) FILTER (WHERE type='TRACE_GAP') AS gaps,
           count(*) FILTER (WHERE ts_ns IS NULL AND type NOT IN ('CLOCK','BUFFER','BUFFER_END','TRACE_GAP')) AS uncalibrated
    FROM events WHERE incident=?1
  ),
  rules(rule, classification, summary, alternative, verify) AS (VALUES
    ('abnormal_exit','observed','Recorder observed an abnormal child exit.',
     'The terminating signal does not identify who or what caused it.', 'Check supervisor logs and exit context.'),
    ('ipc_delay','inference','A matched IPC round trip reached the report threshold.',
     'Queueing, scheduling and service work can all contribute.', 'Inspect send, receive and reply boundaries and both threads.'),
    ('ready_delay','inference','A READY interval reached the report threshold.',
     'Contention or intentional priority policy may explain the wait; this does not prove starvation.',
     'Check runnable peers, CPU affinity and priorities over the interval.'),
    ('deadline_violation','observed','An explicit job deadline was exceeded.',
     'Timing evidence establishes the violation, not its cause.', 'Inspect scheduling and IPC for the marked job.'),
    ('deadline_indeterminate','unknown','The available evidence cannot establish the job deadline outcome.',
     'The capture may end early, contain gaps, or lack unique calibrated markers.', 'Check marker IDs and capture coverage.'),
    ('trace_gap','observed','The decoder marked a trace gap.',
     'The missing records and activity inside the gap cannot be recovered from this trace.', 'Check capture filters, ring retention and drop indicators.'),
    ('recorder_drop','observed','The recorder manifest reports drop markers.',
     'The marker count is not the number of records lost.', 'Check the raw SAT artifact and recorder configuration.')
  ),
  -- Numeric record ordinals are scoped to the incident and parser profile.
  candidates(rule, ordinal, refs, version, detail) AS (
    SELECT 'abnormal_exit', -1, json_array(id||':manifest#/child_exit'), NULL,
           json_object('pid',json_extract(manifest,'$.child_exit.pid'),
                       'signal',json_extract(manifest,'$.child_exit.signal'),
                       'wait_status',json_extract(manifest,'$.child_exit.wait_status'))
    FROM i WHERE json_extract(manifest,'$.child_exit.kind')='abnormal_exit'
    UNION ALL
    SELECT 'recorder_drop', -1, json_array(id||':manifest#/drop_markers'), NULL,
           json_object('drop_markers',json_extract(manifest,'$.drop_markers'))
    FROM i WHERE json_type(manifest,'$.drop_markers')='integer' AND json_extract(manifest,'$.drop_markers')>0
    UNION ALL
    SELECT 'trace_gap', record_index, json_array(incident||':'||record_index), NULL,
           json_object('ts_ns',CAST(ts_ns AS TEXT),'cpu',cpu)
    FROM events WHERE incident=?1 AND type='TRACE_GAP'
    UNION ALL
    SELECT 'ready_delay', a.record_index, json_array(a.incident||':'||a.record_index,a.incident||':'||b.record_index),
            d.algorithm_version, json_object('duration_ns',CAST(b.ts_ns-a.ts_ns AS TEXT),'pid',a.pid,'tid',a.tid)
    FROM evidence d JOIN events a ON a.incident=d.incident AND a.record_index=d.source
      JOIN events b ON b.incident=d.incident AND b.record_index=d.endpoint
    WHERE d.incident=?1 AND d.kind='schedule' AND d.value='READY' AND b.ts_ns-a.ts_ns>=?2
    UNION ALL
    SELECT 'ipc_delay', a.record_index,
           json_array(a.incident||':'||a.record_index,a.incident||':'||b.record_index,a.incident||':'||c.record_index),
           x.algorithm_version, json_object('duration_ns',CAST(c.ts_ns-a.ts_ns AS TEXT),
               'reply_algorithm_version',y.algorithm_version)
    FROM evidence x JOIN evidence y ON y.incident=x.incident AND y.source=x.endpoint
      JOIN events a ON a.incident=x.incident AND a.record_index=x.source
      JOIN events b ON b.incident=x.incident AND b.record_index=x.endpoint
      JOIN events c ON c.incident=y.incident AND c.record_index=y.endpoint
    WHERE x.incident=?1 AND x.kind='ipc_request' AND y.kind='ipc_reply' AND x.value='matched' AND y.value='matched'
      AND a.ts_ns<b.ts_ns AND b.ts_ns<c.ts_ns AND c.ts_ns-a.ts_ns>=?2
    UNION ALL
    SELECT CASE json_extract(d.value,'$.status') WHEN 'indeterminate' THEN 'deadline_indeterminate' ELSE 'deadline_violation' END,
           a.record_index, CASE WHEN b.record_index IS NULL THEN json_array(a.incident||':'||a.record_index)
             ELSE json_array(a.incident||':'||a.record_index,a.incident||':'||b.record_index) END,
            d.algorithm_version, json_object('status',json_extract(d.value,'$.status'),
              'absolute_deadline_ns',CAST(json_extract(d.value,'$.absolute_deadline_ns') AS TEXT),
              'lateness_ns',CAST(json_extract(d.value,'$.lateness_ns') AS TEXT),
              'completion_ns',CAST(b.ts_ns AS TEXT))
    FROM evidence d JOIN events a ON a.incident=d.incident AND a.record_index=d.source
      LEFT JOIN events b ON b.incident=d.incident AND b.record_index=d.endpoint
    WHERE d.incident=?1 AND d.kind='deadline'
      AND json_extract(d.value,'$.status') IN ('late','open_violation','indeterminate')
  ),
  ranked AS (
    SELECT *, row_number() OVER (PARTITION BY rule ORDER BY ordinal, refs, version, detail) AS n,
              count(*) OVER (PARTITION BY rule) AS total FROM candidates
  )
SELECT json_object('schema_version',1,'rules_version',1,'incident_id',id,
  'analysis_revision',revision,'parser_version',parser_version,'artifact_sha256',sha256,
  'capture',json_object('target',json_extract(manifest,'$.target'),'build',json_extract(manifest,'$.build'),
    'severity',NULL,'observed_impact',NULL,'replay_result',NULL,
    'trigger',coalesce(json_extract(manifest,'$.child_exit.kind'),
      CASE WHEN json_extract(manifest,'$.manual_signals')>0 THEN 'manual' END),
    'recorder_clock_domain',json_extract(manifest,'$.clock_domain'),'trigger_ns',json_extract(manifest,'$.trigger_ns'),
    'actual_pretrigger_ns',json_extract(manifest,'$.actual_pretrigger_ns'),
    'drop_markers',json_extract(manifest,'$.drop_markers'),'sat_clock_domain','sat-cycles',
    'first_sat_ns',CAST(first AS TEXT),'last_sat_ns',CAST(last AS TEXT),
    'events',coverage.events,'trace_gaps',gaps,'uncalibrated_events',uncalibrated),
    'demo',json_type(manifest,'$.demo')='true',
    'demo_scenario',json_extract(manifest,'$.demo_scenario'),
   'trigger_utc',CASE WHEN json_type(manifest,'$.trigger_unix_seconds')='integer'
     AND json_extract(manifest,'$.trigger_unix_seconds')>0
     THEN strftime('%Y-%m-%d %H:%M:%S',json_extract(manifest,'$.trigger_unix_seconds'),'unixepoch') END,
   'policy',json_object('delay_threshold_ns',CAST(?2 AS TEXT),'samples_per_rule',?3,'timeline_limit',20),
  'findings', (SELECT json_group_array(json(entry)) FROM (
    SELECT json_object('id',?1||':'||r.rule||':'||r.ordinal,'rule',r.rule,
      'classification',classification,'summary',summary,'alternative',alternative,'verification',verify,
       'evidence_ids',json(refs),'algorithm_version',version,'details',json(detail),
       'first_evidence_ns',(SELECT CAST(ts_ns AS TEXT) FROM events WHERE incident=?1 AND record_index=r.ordinal)) AS entry
     FROM ranked r JOIN rules USING (rule) WHERE n<=?3 ORDER BY r.rule,n
  )),
  'finding_counts', (SELECT json_group_object(rule,total) FROM
    (SELECT rule,total FROM ranked WHERE n=1 ORDER BY rule)),
  'timeline', (SELECT json_group_array(json(entry)) FROM (
    SELECT json_object('event_id',incident||':'||record_index,'type',type,'ts_ns',CAST(ts_ns AS TEXT),
        'cpu',cpu,'pid',pid,'tid',tid) AS entry
     FROM events WHERE incident=?1 AND (type IN ('TRACE_GAP','TASK_RELEASE','TASK_COMPLETE','PROCESS_EXIT') OR
       (?3<20 AND record_index IN (SELECT record_index FROM events WHERE incident=?1 AND type='PROCESS_CREATE'
                                  AND ts_ns IS NOT NULL ORDER BY ts_ns,record_index LIMIT 2)))
     ORDER BY CASE WHEN ?3<20 THEN ts_ns IS NULL ELSE 0 END,ts_ns,record_index LIMIT 20
  ))) FROM i CROSS JOIN coverage
)sql");
    report.bind(1, incident);
    report.bind(2, Number{5000000});
    report.bind(3, Number{compact ? 2 : 20});
    if (!report.row()) throw ipc::Error(ENOENT, "incident not found");
    auto json = report.text(0);
    if (!markdown) return json + '\n';

    // Render data as indented code, never as active Markdown or HTML.
    std::string out = "# IRIS incident report\n\n";
    Statement metadata(db, R"sql(SELECT json_remove(?,'$.findings','$.timeline'))sql");
    metadata.bind(1, json);
    metadata.row();
    out += "## Capture and analysis\n\n    " + metadata.text(0) + "\n\n## Findings\n\n";
    Statement findings(db, R"sql(SELECT json_extract(value,'$.classification'),json_extract(value,'$.summary'),
       json_extract(value,'$.alternative'),json_extract(value,'$.verification'),
       json_remove(value,'$.summary','$.alternative','$.verification') FROM json_each(?,'$.findings') ORDER BY key)sql");
    findings.bind(1, json);
    bool found = false;
    while (findings.row()) {
        found = true;
        out += "### " + findings.text(0) + ": " + findings.text(1) + "\n\n" +
               "Alternative or limitation: " + findings.text(2) + "\n\nVerify: " + findings.text(3) +
               "\n\n    " + findings.text(4) + "\n\n";
    }
    if (!found) out += "No rule matched. This does not establish that no problem occurred.\n\n";
    out += "## Timeline highlights\n\n";
    Statement timeline(db, "SELECT value FROM json_each(?,'$.timeline') ORDER BY key");
    timeline.bind(1, json);
    bool observed = false;
    while (timeline.row()) {
        observed = true;
        out += "    " + timeline.text(0) + '\n';
    }
    if (!observed) out += "No timeline highlights in this capture.\n";
    return out;
}
} // namespace iris::client
