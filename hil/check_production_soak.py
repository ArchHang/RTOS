"""Independently validate the F446 production_soak UART capture and run metadata."""

import argparse
from collections import Counter
from dataclasses import dataclass
from datetime import datetime
import json
from pathlib import Path
import re
import sys


MINIMUM_SECONDS = 900
TICK_HZ = 1000
PROGRESS_INTERVAL = 5 * TICK_HZ
PROGRESS_TOLERANCE = TICK_HZ - 1
SOURCE_SAMPLE_STRIDE = 16
LEASE_INTERVAL = 64
USB_SAMPLE_INTERVAL = 32
USB_RECONFIGURE_INTERVAL = 256
USB_SAMPLE_IRQS = 8
RECORD = re.compile(r"^(STRESS|SOAK)\|([A-Z_]+)\|(.*)$")
FIELD = re.compile(r"(?:^|[|\s])([a-z][a-z0-9_]*)=([^|\s]+)")
FAILURE = re.compile(r"(?:^|[|\s])(?:FAIL|status=FAIL)(?:$|[|\s])")


class ValidationError(Exception):
    """A required observation is invalid or missing."""


@dataclass(frozen=True)
class Record:
    name: str
    line: int
    fields: dict

    def number(self, field):
        value = self.fields.get(field, "")
        if not re.fullmatch(r"-?[0-9]+", value):
            raise ValidationError(f"{self.name} line {self.line}: invalid or missing {field}")
        return int(value)


def require(condition, message):
    if not condition:
        raise ValidationError(message)


def parse_capture(log_text):
    records = []
    observed_begin = False
    for index, line in enumerate(log_text.splitlines(), start=1):
        if observed_begin and "System init done" in line:
            raise ValidationError(f"board restarted at line {index}")
        match = RECORD.fullmatch(line.strip())
        if not match:
            continue
        domain, kind, data = match.groups()
        name = f"{domain}|{kind}"
        require(not FAILURE.search(line), f"firmware reported failure at line {index}: {line}")
        if name == "STRESS|BEGIN":
            observed_begin = True
        require(observed_begin, f"{name} before STRESS|BEGIN at line {index}")
        pairs = FIELD.findall(data)
        fields = dict(pairs)
        require(len(fields) == len(pairs), f"duplicate field in {name} line {index}")
        records.append(Record(name, index, fields))
    return records


def find_records(records, name):
    return [record for record in records if record.name == name]


def find_one(records, name):
    matches = find_records(records, name)
    require(len(matches) == 1, f"expected one {name}, saw {len(matches)}")
    return matches[0]


def check_positive(record, *fields):
    for field in fields:
        require(record.number(field) > 0, f"{record.name}: {field} made no positive progress")


def check_zero(record, *fields):
    for field in fields:
        require(record.number(field) == 0, f"{record.name}: {field} must be zero")


def check_phase_progress(records, declared_ticks, clock):
    phases = find_records(records, "STRESS|PHASE")
    progress = find_records(records, "STRESS|PROGRESS")
    pipe_progress = find_records(records, "SOAK|PIPE_PROGRESS")
    require([phase.number("phase") for phase in phases] == [1, 2, 3],
            "expected exactly three ordered normal, peak, and recovery phases")
    require(sum(phase.number("ticks") for phase in phases) == declared_ticks,
            "phase durations do not total the requested duration")
    require(len(progress) == len(pipe_progress),
            "pipeline and controller must report the same number of samples")
    for stress, pipe, following in zip(progress, pipe_progress, [*progress[1:], clock]):
        require(stress.line < pipe.line < following.line,
                "pipeline sample must immediately follow the corresponding progress interval")

    complete_ticks = 0
    previous_received = 0
    previous_pipe = (0, 0, 0, 0)
    for phase, next_phase in zip(phases, [*phases[1:], clock]):
        phase_id = phase.number("phase")
        duration = phase.number("ticks")
        require(duration > 0, f"empty phase {phase_id}")
        samples = [
            (stress, pipe)
            for stress, pipe in zip(progress, pipe_progress)
            if phase.line < stress.line < next_phase.line
        ]
        slots = [*range(PROGRESS_INTERVAL, duration, PROGRESS_INTERVAL), duration]
        require(len(samples) == len(slots),
                f"phase {phase_id}: expected {len(slots)} progress samples, saw {len(samples)}")

        previous_ticks = 0
        for position, (slot, (stress, pipe)) in enumerate(zip(slots, samples)):
            ticks = stress.number("ticks")
            is_terminal = position == len(slots) - 1
            max_ticks = slot if is_terminal else min(slot + PROGRESS_TOLERANCE, duration - 1)
            require(slot <= ticks <= max_ticks and ticks > previous_ticks,
                    f"phase {phase_id}: missing or late progress around tick {slot}, got {ticks}")
            require(stress.number("phase") == phase_id, "progress assigned to incorrect phase")
            require(stress.line < pipe.line < next_phase.line,
                    f"phase {phase_id}: pipeline sample is outside its controller sample's phase")
            require(pipe.number("seconds") == (complete_ticks + ticks) // TICK_HZ,
                    f"phase {phase_id}: pipeline progress timestamp differs from controller")
            check_zero(stress, "errors")
            check_zero(pipe, "errors")
            received = stress.number("recv")
            require(received > previous_received, f"phase {phase_id} intake stalled")
            current_pipe = tuple(
                pipe.number(field) for field in ("offered", "admitted", "committed", "aborted")
            )
            offered, admitted, committed, aborted = current_pipe
            require(all(current >= previous for current, previous in
                        zip(current_pipe, previous_pipe))
                    and all(current > previous for current, previous in
                            zip(current_pipe[:3], previous_pipe[:3])),
                    f"phase {phase_id} pipeline stalled or counters decreased")
            # The controller and pipeline snapshots are separated by UART output.
            require(committed + aborted <= admitted <= offered,
                    f"phase {phase_id} invalid pipeline progress ledger")
            previous_received = received
            previous_pipe = current_pipe
            previous_ticks = ticks
        complete_ticks += duration
    require(len(progress) == sum((phase.number("ticks") - 1) // PROGRESS_INTERVAL + 1
                                 for phase in phases),
            "controller progress outside declared phases")
    return previous_received, previous_pipe, len(progress)


def check_workers(records, count):
    workers = find_records(records, "STRESS|WORKER")
    require([worker.number("id") for worker in workers] == list(range(count)),
            "incomplete or duplicated worker ledger")
    for worker in workers:
        worker_id = worker.number("id")
        require(worker.number("priority") == worker_id + 5,
                f"worker {worker_id} priority did not return to its initial value")
        check_positive(worker, "heartbeat", "stack_free_words", "switches")
        # Worker 13 deliberately waits on a never-set event; its result is timeout coverage.
        if worker_id != 13:
            check_positive(worker, "completed")


def check_sources(records, last_received):
    sources = find_records(records, "STRESS|SOURCE")
    require([source.number("source") for source in sources] == list(range(6)),
            "incomplete or duplicated source ledger")
    validated = 0
    expected_offered = 0
    for source in sources:
        check_positive(source, "sent")
        check_zero(source, "pending")
        sent = source.number("sent")
        require(sent == source.number("validated") == source.number("prefix"),
                f"source {source.number('source')} lost, duplicated or reordered accepted identities")
        validated += sent
        expected_offered += (sent + SOURCE_SAMPLE_STRIDE - 1) // SOURCE_SAMPLE_STRIDE
    require(validated >= last_received, "final source total below the last progress sample")
    return validated, expected_offered


def check_stress_coverage(records):
    coverage = find_one(records, "STRESS|COVERAGE")
    minimum = {
        "queue_recv_waiters": 4, "queue_send_waiters": 1, "sem_waiters": 2,
        "lease_waiters": 1, "event_waiters": 3, "mutex_waiters": 1,
        "pi_observed": 1, "high_full": 1, "recovery_empty": 1,
    }
    for field, limit in minimum.items():
        require(coverage.number(field) >= limit, f"coverage below threshold: {field}")
    checks = Counter(
        record.fields.get("name") for record in find_records(records, "STRESS|CHECK")
        if record.fields.get("status") == "PASS"
    )
    for name, count in (
        ("all_sixteen_workers_progress_each_phase", 3), ("irq_backpressure_hit", 1),
        ("task_send_timeout_hit", 1), ("recovery_reaches_empty_queue", 1),
        ("event_any_all_timeout_exercised", 1), ("bounded_graceful_queue_drain", 1),
        ("all_workers_acknowledge_shutdown", 1), ("all_fixture_wait_chains_empty", 1),
        ("all_resource_leases_returned", 1), ("shared_mutex_released", 1),
        ("worker_role_has_real_result", 16),
    ):
        require(checks[name] == count, f"expected {count} successful observations of {name}")

    semaphore = find_one(records, "STRESS|SEMAPHORE")
    check_positive(semaphore, "taken0", "taken1", "accepted")
    require(sum(semaphore.number(name) for name in ("taken0", "taken1", "pending"))
            == semaphore.number("accepted"), "IRQ semaphore credit mismatch")
    control = find_one(records, "STRESS|CONTROL")
    check_zero(control, "misses", "watchdog_misses")
    check_positive(control, "deadline_ticks")
    require(control.number("response_max") <= control.number("deadline_ticks"),
            "control response exceeded its deadline")
    mask = find_one(records, "STRESS|MASK")
    check_positive(mask, "safe_checks")
    check_zero(mask, "leaks")
    heap = find_one(records, "STRESS|HEAP")
    check_positive(heap, "before", "max_before")
    require(heap.number("before") == heap.number("after")
            and heap.number("max_before") == heap.number("max_after"), "heap failed to recover")

    irq = find_one(records, "STRESS|IRQ")
    check_zero(irq, "errors")
    check_positive(irq, "entries0", "entries1", "nested", "forced")
    require(irq.number("depth_max") >= 2, "syscall-priority IRQ nesting absent")
    priority_zero = find_one(records, "STRESS|HIGHIRQ")
    check_positive(priority_zero, "entries", "natural", "nested", "triple", "forced_requests")
    check_zero(priority_zero, "errors", "running", "reload_timeouts")
    require(priority_zero.number("restored") == 1
            and priority_zero.number("forced_requests") == priority_zero.number("forced_observed"),
            "priority-zero IRQ accounting or restoration failed")
    account = find_one(records, "STRESS|HIGHIRQ_ACCOUNT")
    coincident = account.number("coincident")
    spurious = account.number("spurious")
    require(0 <= coincident <= min(priority_zero.number("natural"),
                                   priority_zero.number("forced_observed"))
            and 0 <= spurious <= priority_zero.number("entries")
            and priority_zero.number("entries") + coincident
            == priority_zero.number("natural") + priority_zero.number("forced_observed")
            + spurious, "priority-zero IRQ entry totals do not reconcile")
    return irq.number("entries0") + irq.number("entries1"), priority_zero.number("triple")


def check_pipeline(pipe, pipe_progress, expected_offered):
    check_zero(pipe, "errors")
    names = ("offered", "admitted", "committed", "aborted")
    totals = tuple(pipe.number(field) for field in names)
    offered, admitted, committed, aborted = totals
    rejected = pipe.number("rejected")
    require(offered == expected_offered and rejected >= 0 and offered == admitted + rejected,
            "pipeline admission ledger mismatch")
    require(admitted == committed + aborted, "pipeline completion ledger mismatch")
    require(all(final >= last for final, last in zip(totals, pipe_progress)),
            "pipeline final counters below progress totals")
    check_positive(pipe, "committed", "aborted", "batches", "leases", "heap", "jobs",
                   "pool_capacity", "checksum_agrees")
    require(pipe.number("leases") == aborted and pipe.number("checksum_agrees") == 1,
            "pipeline lease counts or end-to-end checksum disagree")
    require(aborted == admitted // LEASE_INTERVAL
            and pipe.number("jobs") == (admitted + LEASE_INTERVAL - 1) // LEASE_INTERVAL,
            "programmed lease expiry or dynamic audit job was skipped")
    require(pipe.number("pool_free") == pipe.number("pool_capacity"),
            "pipeline retained a pool block")
    return dict(zip(names, totals)) | {"rejected": rejected}


def check_usb(usb, pipeline_committed):
    check_zero(usb, "errors", "outstanding")
    check_positive(usb, "commits", "sent", "acked", "cdc", "hid", "msc", "sessions", "irq")
    commits = usb.number("commits")
    require(commits == usb.number("sent") == usb.number("acked"),
            "USB messages were lost, duplicated, or remained unconfirmed")
    require(commits == pipeline_committed, "pipeline and USB commit totals differ")
    samples = (commits + USB_SAMPLE_INTERVAL - 1) // USB_SAMPLE_INTERVAL
    sessions = (commits + USB_RECONFIGURE_INTERVAL - 1) // USB_RECONFIGURE_INTERVAL
    require(usb.number("cdc") == usb.number("hid") == usb.number("msc") == samples,
            "CDC, HID and MSC control-path evidence does not reconcile")
    require(usb.number("sessions") == sessions
            and usb.number("irq") == samples * USB_SAMPLE_IRQS + sessions + 1,
            "USB reconfigurations or EXTI3 transport interrupts do not reconcile")
    return commits


def parse_timestamp(value):
    require(isinstance(value, str), "missing run metadata timestamp")
    normalized = re.sub(r"(\.\d{6})\d+", r"\1", value)
    try:
        timestamp = datetime.fromisoformat(normalized.replace("Z", "+00:00"))
    except ValueError as error:
        raise ValidationError(f"invalid run metadata timestamp: {value}") from error
    require(timestamp.utcoffset() is not None, "run timestamp requires an explicit timezone")
    return timestamp


def check_run_metadata(metadata, declared_seconds):
    require(isinstance(metadata, dict), "run metadata must contain a JSON object")
    require(metadata.get("flashed") is True and metadata.get("terminator_seen") is True,
            "run metadata must record a verified flash and an observed terminator")
    require(metadata.get("failure_lines") == [], "run metadata reports firmware failures")
    started = parse_timestamp(metadata.get("started"))
    finished = parse_timestamp(metadata.get("finished"))
    elapsed = (finished - started).total_seconds()
    require(elapsed >= declared_seconds,
            f"host recorded only {elapsed:.3f} s for a {declared_seconds} s run")
    return elapsed


def validate(log_text, metadata, minimum_seconds):
    records = parse_capture(log_text)
    start = find_one(records, "STRESS|BEGIN")
    summary = find_one(records, "STRESS|SUMMARY")
    done = find_one(records, "STRESS|DONE")
    clock = find_one(records, "SOAK|CLOCK")
    pipe = find_one(records, "SOAK|PIPE")
    usb = find_one(records, "SOAK|USB")
    fpu = find_one(records, "SOAK|FPU")
    heap = find_one(records, "SOAK|HEAP")
    require(clock.line < min(fpu.line, pipe.line, usb.line, heap.line)
            <= max(fpu.line, pipe.line, usb.line, heap.line)
            < summary.line < done.line == records[-1].line,
            "terminal records are absent, misplaced or followed by extra scenario output")
    seconds = start.number("seconds")
    workers = start.number("workers")
    require(seconds >= minimum_seconds, f"configured {seconds} s, required {minimum_seconds} s")
    require(workers == 16, "expected sixteen fixture workers")
    check_zero(start, "inject")
    check_zero(summary, "fail", "worker_errors")
    check_zero(done, "status")
    check_positive(summary, "pass")
    positive_checks = sum(event.fields.get("status") == "PASS"
                          for event in find_records(records, "STRESS|CHECK"))
    require(positive_checks == summary.number("pass"), "final check count differs from the UART log")

    ticks = clock.number("ticks")
    require(clock.number("tick_hz") == TICK_HZ and ticks >= seconds * TICK_HZ,
            "board clock did not cover the declared duration")
    host_elapsed = check_run_metadata(metadata, seconds)
    received, pipe_progress, samples = check_phase_progress(records, seconds * TICK_HZ, clock)
    check_workers(records, workers)
    validated, expected_offered = check_sources(records, received)
    irq_entries, triple_nested = check_stress_coverage(records)
    pipeline = check_pipeline(pipe, pipe_progress, expected_offered)
    usb_commits = check_usb(usb, pipeline["committed"])
    check_zero(fpu, "errors")
    rounds = [fpu.number("rounds_a"), fpu.number("rounds_b")]
    require(min(rounds) >= seconds * 20, "floating-point context probes made insufficient progress")
    check_positive(heap, "allocations")
    require(heap.number("allocations") == heap.number("frees"), "heap operation totals differ")
    return {
        "status": "PASS",
        "declared_seconds": seconds,
        "board_ticks": ticks,
        "tick_hz": TICK_HZ,
        "host_capture_seconds": host_elapsed,
        "progress_samples": samples,
        "worker_count": workers,
        "checks_passed": summary.number("pass"),
        "validated_source_packets": validated,
        "timer_irq_entries": irq_entries,
        "triple_nested_irqs": triple_nested,
        "pipeline": pipeline,
        "usb_commits": usb_commits,
        "fpu_rounds": rounds,
        "heap_allocations": heap.number("allocations"),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="raw log_<tag>.txt from run_hil.ps1")
    parser.add_argument("--run-json", type=Path, required=True, help="matching run_<tag>.json")
    parser.add_argument("--minimum-seconds", type=int, default=MINIMUM_SECONDS,
                        help="only lower this for an explicitly short preflight")
    parser.add_argument("--output", type=Path, help="write validated results to a new file")
    args = parser.parse_args()
    if args.minimum_seconds <= 0:
        parser.error("--minimum-seconds must be positive")
    try:
        metadata = json.loads(args.run_json.read_text(encoding="utf-8-sig"))
        result = validate(args.log.read_text(encoding="utf-8-sig"), metadata, args.minimum_seconds)
        output = json.dumps(result, indent=2) + "\n"
        if args.output is not None:
            with args.output.open("x", encoding="utf-8") as report:
                report.write(output)
    except (OSError, ValueError, ValidationError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print(output, end="")
    return 0


if __name__ == "__main__":
    sys.exit(main())
