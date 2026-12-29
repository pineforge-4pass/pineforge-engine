"""Exercise service lifecycle through real pipes, SQLite and bounded loopback transports."""
import base64
import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time

from native_live_receipts import receipts_by_sequence
from native_live_stdin_idle_e2e import hang_guard

runner, library, gated_library = sys.argv[1:]
hang_guard_seconds = hang_guard()
status_poll_interval_seconds = 0.02
network_silence_stimulus_seconds = 17  # Same stimulus as stdin's default-gap row.
children = []
receipts = []
receiver_mode = "ok"
delivery_started = threading.Event()
receiver_release = threading.Event()
keepalive_started = threading.Event()
keepalive_release = threading.Event()
network_feeds = {}
secret = "service-test-secret-not-public"


def frame(opcode, payload, final=True):
    header = bytes([opcode | (0x80 if final else 0)])
    if len(payload) < 126:
        return header + bytes([len(payload)]) + payload
    return header + bytes([126]) + struct.pack("!H", len(payload)) + payload


def client_frame(stream):
    header = stream.read(2)
    assert len(header) == 2 and header[1] & 0x80, ("invalid masked client frame", header)
    length = header[1] & 0x7f
    if length in (126, 127):
        size = 2 if length == 126 else 8
        extended = stream.read(size)
        assert len(extended) == size, "truncated client frame length"
        length = int.from_bytes(extended, "big")
    mask = stream.read(4)
    assert len(mask) == 4, "truncated client frame mask"
    body = stream.read(length)
    assert len(body) == length, "truncated client frame body"
    return header[0], bytes(byte ^ mask[index % 4] for index, byte in enumerate(body))


class Receiver(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.path == "/redelivery":
            receipts.append((self.headers["Idempotency-Key"], body))
        delivery_started.set()
        mode = receiver_mode
        if mode == "hang":
            receiver_release.wait()
        try:
            self.send_response(503 if mode == "fail" else 204)
            self.send_header("Content-Length", "0")
            self.end_headers()
        except OSError:
            pass

    def do_GET(self):
        source = network_feeds.get(self.path)
        if source is not None and source["scheme"] == "http":
            self.close_connection = True
            try:
                self.send_response(200)
                self.send_header("Content-Length", str(len(source["body"])))
                self.end_headers()
                source["started"].set()
                source["send_input"].wait()
                self.wfile.write(source["prefix"])
                self.wfile.flush()
                source["prefix_sent"].set()
                source["release"].wait()
                self.wfile.write(source["body"][len(source["prefix"]):])
                self.wfile.flush()
            except OSError:
                pass
            return
        if self.path == "/slow-http":
            time.sleep(3)
            try:
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()
            except OSError:
                pass
            return
        accept = base64.b64encode(hashlib.sha1((self.headers["Sec-WebSocket-Key"] +
            "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.close_connection = True
        try:
            if source is not None:
                if source["subscription"] is not None:
                    source["received_subscription"] = client_frame(self.rfile)
                source["started"].set()
                source["send_input"].wait()
                if source["prefix"]:
                    self.wfile.write(frame(1, source["prefix"], False))
                    self.wfile.flush()
                source["prefix_sent"].set()
                source["release"].wait()
                self.wfile.write(frame(0 if source["prefix"] else 1,
                    source["body"][len(source["prefix"]):]))
                self.wfile.write(frame(8, b""))
                self.wfile.flush()
            elif self.path == "/keepalive":
                keepalive_started.set()
                while not keepalive_release.wait(0.05):
                    self.wfile.write(frame(10, b"alive"))
                    self.wfile.flush()
                self.wfile.write(frame(1, json.dumps(events[0]).encode()))
                self.wfile.flush()
            elif self.path == "/partial":
                self.wfile.write(frame(1, b"{", False))
                self.wfile.flush()
                for _ in range(20):
                    time.sleep(0.1)
                    self.wfile.write(frame(10, b"alive"))
                    self.wfile.flush()
            else:
                time.sleep(3)
        except OSError:
            pass

    def log_message(self, *args):
        pass


server = ThreadingHTTPServer(("127.0.0.1", 0), Receiver)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
endpoint = f"127.0.0.1:{server.server_port}"


def wait_for(predicate, timeout=None):
    started = time.monotonic()
    while True:
        try:
            result = predicate()
            if result:
                return result
        except (FileNotFoundError, json.JSONDecodeError, sqlite3.OperationalError):
            pass
        if timeout is not None and time.monotonic() - started >= timeout:
            raise AssertionError("service condition did not become ready within the hang guard")
        time.sleep(status_poll_interval_seconds)


def invoke(arguments, code=0, stdin=None, env=None, error=None):
    result = subprocess.run([runner] + list(map(str, arguments)), input=stdin, text=True,
        capture_output=True, env=env)
    assert result.returncode == code, (arguments, result.returncode, result.stdout, result.stderr)
    assert secret not in result.stdout + result.stderr
    if error is not None:
        assert error in result.stderr.splitlines(), result.stderr
    return result.stdout


def query(ledger, sql, arguments=()):
    with sqlite3.connect(ledger) as database:
        return database.execute(sql, arguments).fetchall()


def status(path):
    return json.loads(path.read_text())


def publish_request(controls, document):
    path = controls / (document["request_id"] + ".request.json")
    staging = path.with_suffix(".tmp")
    staging.write_text(json.dumps(document))
    staging.replace(path)


def finish(process, code=0, stop=True, signal_number=signal.SIGTERM, timeout=None):
    if stop:
        process.send_signal(signal_number)
    else:
        process.wait(timeout=timeout)
    output, errors = process.communicate(timeout=timeout)
    assert process.returncode == code, (process.returncode, output, errors)
    assert secret not in output + errors
    return output


try:
    with tempfile.TemporaryDirectory(prefix="pineforge-service-e2e-") as directory:
        root = Path(directory)
        warmup = root / "warmup.csv"
        warmup.write_text("timestamp,open,high,low,close,volume\n" +
            "".join(f"{index * 180000},100,101,99,100,4\n" for index in range(1)))
        events = [{"type": "bar", "bar": {"ts_open": index * 180000, "o": 100 + index,
            "h": 102 + index, "l": 99 + index, "c": 101 + index, "v": 4, "trade_count": 4}}
            for index in range(1, 9)]
        batch = json.dumps({"type": "batch", "events": events}) + "\n"
        feed = root / "feed.jsonl"
        feed.write_text(batch)

        def network_source(name, scheme, prefix_bytes=0):
            body = batch.encode()
            source = {"scheme": scheme, "body": body, "prefix": body[:prefix_bytes],
                "subscription": None,
                "started": threading.Event(), "send_input": threading.Event(),
                "prefix_sent": threading.Event(), "release": threading.Event()}
            path = f"/{name}-{scheme}"
            network_feeds[path] = source
            return f"{scheme}://{endpoint}{path}", source

        def feed_idle_sample(health):
            metrics = status(health)["metrics"]
            assert "feed_idle_ms" in metrics, "feed_idle_ms key missing"
            value = metrics["feed_idle_ms"]
            if value is None:
                return None
            assert type(value) is int, metrics
            return (value,)

        def base(ledger, module=library, mode="bars"):
            return ["run", "--strategy", module, "--warmup", warmup, "--mode", mode,
                "--script-tf", "3", "--symbol", "TEST:MOCK", "--ledger", ledger]

        def start(name, extra=(), module=library, env=None, mode="bars"):
            ledger, health = root / (name + ".sqlite"), root / (name + ".status.json")
            process = subprocess.Popen([runner] + list(map(str, base(ledger, module, mode) +
                ["--status-file", health, "--feed", "-"] + list(extra))), stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
            children.append(process)
            wait_for(lambda: health.exists() and status(health).get("state") == "running")
            assert process.poll() is None
            return process, ledger, health

        def export(ledger):
            return json.loads(invoke(["report", "--ledger", ledger]))

        for suffix, options in (("unset", []), ("zero", ["--max-ledger-bytes", "0"])):
            process, ledger, health = start("service-" + suffix, options)
            process.stdin.write(batch)
            process.stdin.flush()
            wait_for(lambda: query(ledger, "SELECT count(*) FROM inputs") == [(1,)])
            finish(process)
            assert export(ledger)["input_cursor"] == 1
        for name, options in (("unbounded", ["--ledger-unbounded"]),
                              ("explicit-zero", ["--max-ledger-bytes", "0", "--ledger-unbounded"])):
            process, ledger, health = start(name, options)
            process.stdin.write(batch)
            process.stdin.flush()
            wait_for(lambda: query(ledger, "SELECT count(*) FROM inputs") == [(1,)])
            finish(process)
            assert export(ledger)["input_cursor"] == 1
        for suffix, options in (("default", []), ("zero", ["--max-ledger-bytes", "0"])):
            ledger = root / ("ordinary-" + suffix + ".sqlite")
            health = root / ("ordinary-" + suffix + ".status.json")
            result = json.loads(invoke(base(ledger) + ["--feed", feed, "--status-file", health] + options))
            assert result["inputs_committed"] == 1
            assert type(status(health)["metrics"]["feed_idle_ms"]) is int
        print("PASS service and ordinary unlimited defaults and explicit unlimited opt-out", flush=True)

        baseline = root / "baseline.sqlite"
        invoke(base(baseline, gated_library) + ["--feed", feed])
        expected_report = export(baseline)["report"]

        process, ledger, health = start("probes")
        invoke(["probe", "--status-file", health, "--max-age", "2", "--ready"])
        initial = status(health)["written_at_ms"]
        wait_for(lambda: status(health)["written_at_ms"] > initial)
        assert all(status(health)["readiness"].values())
        assert set(status(health)["metrics"]) - {"control_errors"} == {"committed_input", "last_seq", "source_timestamp_ms",
            "source_lag_ms", "feed_idle_ms", "queue_bytes", "ledger_bytes", "ledger_storage", "report_cursor", "targets"}
        assert status(health)["metrics"]["feed_idle_ms"] is None
        duplicate = subprocess.run([runner] + list(map(str, base(ledger) + ["--feed", feed,
            "--status-file", health])), capture_output=True, text=True)
        assert duplicate.returncode == 1 and status(health)["liveness"]["alive"]
        process.stdin.write("{")
        process.stdin.flush()
        finish(process)
        assert query(ledger, "SELECT count(*) FROM inputs") == [(0,)]
        assert status(health)["state"] == "stopped"
        invoke(["probe", "--status-file", health, "--max-age", "2"], 1)
        sample = status(health)
        sample["liveness"] = {"alive": True, "control_loop_heartbeat_ms": 1}
        stale = root / "stale.json"
        stale.write_text(json.dumps(sample))
        invoke(["probe", "--status-file", stale, "--max-age", "2"], 1)
        stale.write_text("{")
        invoke(["probe", "--status-file", stale, "--max-age", "2"], 1)
        invoke(["probe", "--status-file", root / "missing", "--max-age", "2"], 1)
        print("PASS probes, private atomic heartbeat, ledger lock and SIGTERM mid-assembly", flush=True)

        process, ledger, health = start("status-failure")
        process.stdin.write(batch)
        process.stdin.flush()
        wait_for(lambda: query(ledger, "SELECT count(*) FROM inputs") == [(1,)])
        before = invoke(["report", "--ledger", ledger])
        health.unlink()
        health.mkdir()
        wait_for(lambda: process.poll() is not None)
        output, errors = process.communicate()
        assert process.returncode == 1 and "service status publication failed" in errors, (output, errors)
        assert invoke(["report", "--ledger", ledger]) == before
        print("PASS status-publication failure is fatal with committed report intact", flush=True)

        for phase in ("message", "commit"):
            gate = root / (phase + ".gate")
            environment = dict(os.environ, PINEFORGE_TEST_MESSAGE_GATE=str(gate))
            process, ledger, health = start(phase, module=gated_library, env=environment)
            blocker = sqlite3.connect(ledger) if phase == "commit" else None
            if blocker:
                blocker.execute("BEGIN IMMEDIATE")
                Path(str(gate) + ".resume").touch()
            process.stdin.write(batch)
            process.stdin.flush()
            wait_for(gate.exists)
            time.sleep(0.15)
            assert query(ledger, "SELECT count(*) FROM inputs") == [(0,)]
            process.send_signal(signal.SIGTERM)
            if blocker:
                blocker.rollback()
                blocker.close()
            else:
                Path(str(gate) + ".resume").touch()
            finish(process, stop=False)
            assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
            assert query(ledger, "SELECT count(*) FROM report_snapshots") == [(2,)]
            assert export(ledger)["report"] == expected_report
            before = invoke(["report", "--ledger", ledger])
            invoke(base(ledger, gated_library) + ["--feed", feed])
            assert invoke(["report", "--ledger", ledger]) == before
        process, ledger, health = start("message", module=gated_library)
        assert not status(health)["readiness"]["verified_source_prefix"]
        invoke(["probe", "--status-file", health, "--max-age", "2"])
        invoke(["probe", "--status-file", health, "--max-age", "2", "--ready"], 1)
        process.stdin.write(batch)
        process.stdin.flush()
        wait_for(lambda: status(health)["ready"])
        finish(process, signal_number=signal.SIGINT)
        process, ledger, health = start("gap", mode="ticks")
        ticks = [{"type": "tick", "ts": 180001, "seq": sequence, "price": 100, "qty": 1}
            for sequence in (1, 3)]
        process.stdin.write("".join(json.dumps(tick) + "\n" for tick in ticks))
        process.stdin.flush()
        finish(process, 1, stop=False)
        assert not status(health)["readiness"]["no_unhealed_input_gap"]
        print("PASS SIGTERM during engine message and SQLite write acquisition; exact restart reports", flush=True)

        routes = root / "routes.json"
        routes.write_text(json.dumps({"schema_version": 1, "default_target": "default",
            "targets": {"default": {"url": f"http://{endpoint}/actions", "secret_env": "SERVICE_TEST_HMAC"}},
            "rules": [], "delivery": {"max_in_flight": 8, "connect_timeout_ms": 100,
                "total_timeout_ms": 500, "transport_retries": 0}}))
        routed = ["--webhook-routes", routes, "--allow-insecure-http"]
        environment = dict(os.environ, SERVICE_TEST_HMAC=secret)
        receiver_mode = "hang"
        delivery_started.clear()
        process, ledger, health = start("delivery", routed, env=environment)
        process.stdin.write(batch)
        process.stdin.flush()
        delivery_started.wait()
        finish(process)
        assert not receiver_release.is_set()
        assert status(health)["state"] == "stopped"
        receiver_release.set()
        assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
        assert export(ledger)["report"] == expected_report
        assert query(ledger, "SELECT count(*) FROM events")[0][0] > 0
        assert secret not in health.read_text() and endpoint not in health.read_text()
        print("PASS SIGTERM mid-delivery while receiver remains blocked, with durable outbox", flush=True)

        receiver_mode = "fail"
        receipts.clear()
        redelivery_routes = json.loads(routes.read_text())
        redelivery_routes["targets"]["default"]["url"] = f"http://{endpoint}/redelivery"
        redelivery_routes["delivery"].update(connect_timeout_ms=1000, total_timeout_ms=3000)
        routes.write_text(json.dumps(redelivery_routes))
        controls = root / "control"
        process, ledger, health = start("redelivery", routed + ["--control-dir", controls], env=environment)
        process.stdin.write(batch)
        process.stdin.flush()
        wait_for(lambda: query(ledger, "SELECT count(*) FROM delivery_log WHERE phase='completed'") == [(4,)])
        wait_for(lambda: len(receipts) == 4)
        deployment = query(ledger, "SELECT identity FROM metadata")[0][0]
        receipt_sequence = lambda receipt: json.loads(receipt[1])["sequence"]
        original = receipts_by_sequence(receipts, receipt_sequence)
        assert set(original) == set(range(1, 5))
        wait_for(lambda: status(health)["metrics"]["targets"]["default"]["pending_count"] == 4)
        assert status(health)["metrics"]["targets"]["default"]["oldest_age_ms"] >= 0
        invoke(["redeliver", "--ledger", ledger, "--deployment", deployment,
            "--target", "default"], 1, env=environment)
        receiver_mode = "ok"
        response = json.loads(invoke(["redeliver", "--ledger", ledger, "--deployment", deployment,
            "--target", "default", "--failed-only", "--control-dir", controls]))
        identifier = response["request_id"]
        acknowledgment = controls / (identifier + ".ack.json")
        wait_for(acknowledgment.exists)
        assert json.loads(acknowledgment.read_text())["selected"] == 4
        wait_for(lambda: query(ledger, "SELECT count(*) FROM delivery_log WHERE request_id=? AND phase='completed'",
            (identifier,)) == [(4,)])
        wait_for(lambda: len(receipts) == 8)
        # Counts delimit completed phases, not the submission order within a phase.
        assert receipts_by_sequence(receipts[4:], receipt_sequence) == original
        duplicate_request = {"schema_version": "pineforge-redelivery-request/v1", "deployment": deployment,
            "request_id": identifier, "target": "default", "from": 1, "failed_only": True}
        acknowledgement_time = acknowledgment.stat().st_mtime_ns
        publish_request(controls, duplicate_request)
        wait_for(lambda: acknowledgment.stat().st_mtime_ns != acknowledgement_time)
        assert query(ledger, "SELECT count(*) FROM delivery_log WHERE request_id=? AND phase='completed'",
            (identifier,)) == [(4,)]
        from_sequence = 4
        expected_selected = {sequence: receipt for sequence, receipt in original.items()
            if sequence >= from_sequence}
        # The two words are new, here and below: what has been taken is sent again only to whoever asks for it.
        selected = json.loads(invoke(["redeliver", "--ledger", ledger, "--deployment", deployment,
            "--target", "default", "--from", str(from_sequence), "--include-delivered", "--yes",
            "--control-dir", controls]))["request_id"]
        wait_for(lambda: query(ledger, "SELECT count(*) FROM delivery_log WHERE request_id=? AND phase='completed'",
            (selected,)) == [(1,)])
        wait_for(lambda: len(receipts) == 9)
        assert receipts_by_sequence(receipts[8:], receipt_sequence) == expected_selected
        bad_identifier = "d" * 64
        duplicate_request.update(request_id=bad_identifier, deployment="wrong", from_ignored=1)
        publish_request(controls, duplicate_request)
        wait_for(lambda: (controls / (bad_identifier + ".ack.json")).exists())
        assert not json.loads((controls / (bad_identifier + ".ack.json")).read_text())["accepted"]
        before = invoke(["report", "--ledger", ledger])
        finish(process)
        assert invoke(["report", "--ledger", ledger]) == before
        delivery_rows = query(ledger, "SELECT * FROM delivery_log ORDER BY log_id")
        process, ledger, health = start("redelivery", routed + ["--control-dir", controls], env=environment)
        for noop_identifier in ("e" * 64, "f" * 64):
            publish_request(controls, {"schema_version": "pineforge-redelivery-request/v1",
                "deployment": deployment, "request_id": noop_identifier, "target": "default",
                "from": 1000000, "failed_only": True})
            noop_acknowledgment = controls / (noop_identifier + ".ack.json")
            wait_for(noop_acknowledgment.exists)
            assert json.loads(noop_acknowledgment.read_text())["accepted"]
            assert json.loads(noop_acknowledgment.read_text())["selected"] == 0
        assert query(ledger, "SELECT * FROM delivery_log ORDER BY log_id") == delivery_rows
        finish(process)
        assert len(receipts) == 9
        before_attempts = query(ledger, "SELECT * FROM delivery_log ORDER BY log_id")
        invoke(["redeliver", "--ledger", ledger, "--deployment", deployment, "--target", "default",
            "--from", str(from_sequence), "--max-ledger-bytes", "1"], 3, env=environment)
        assert len(receipts) == 9
        assert query(ledger, "SELECT * FROM delivery_log ORDER BY log_id") == before_attempts
        invoke(["redeliver", "--ledger", ledger, "--deployment", deployment, "--target", "default",
            "--from", str(from_sequence), "--include-delivered", "--yes",
            "--max-ledger-bytes", "64000000"], env=environment)
        assert len(receipts) == 10
        assert receipts_by_sequence(receipts[9:], receipt_sequence) == expected_selected
        print("PASS live failed/selected redelivery, stable IDs, dedup, restart, audit and offline budget/lock", flush=True)

        typo = root / "missing-control"
        invoke(["redeliver", "--ledger", ledger, "--deployment", deployment, "--target", "default",
            "--control-dir", typo], 1)
        assert not typo.exists()
        invoke(["redeliver", "--ledger", ledger, "--deployment", deployment, "--target", "default",
            "--control-dir", controls], 1)
        broken = root / "broken-control"
        process, ledger, health = start("control-errors", ["--control-dir", broken])
        (broken / ("1" * 64 + ".request.json")).mkdir()
        outside = root / "outside.json"
        outside.write_text("{}")
        (broken / ("2" * 64 + ".request.json")).symlink_to(outside)
        unreadable = broken / ("3" * 64 + ".request.json")
        unreadable.write_text("{}")
        unreadable.chmod(0)
        (broken / ("4" * 64 + ".request.json")).write_text("x" * 20000)
        (broken / ("5" * 64 + ".request.json")).write_text("{")
        wait_for(lambda: status(health)["metrics"]["control_errors"] >= 5)
        assert process.poll() is None and status(health)["state"] == "running"
        process.stdin.write(batch)
        process.stdin.flush()
        wait_for(lambda: query(ledger, "SELECT count(*) FROM inputs") == [(1,)])
        finish(process)
        process, ledger, health = start("control-errors", ["--control-dir", broken])
        wait_for(lambda: status(health)["metrics"]["control_errors"] >= 5)
        assert process.poll() is None and outside.read_text() == "{}"
        finish(process)
        unreadable.chmod(0o600)
        print("PASS invalid control entries survive intake and restart; missing/offline control submission refused", flush=True)

        pipe_ledger = root / "closed-stdout.sqlite"
        pipe = subprocess.Popen([runner] + list(map(str, base(pipe_ledger) + ["--feed", feed, "--report-jsonl"])),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        children.append(pipe)
        pipe.stdout.close()
        assert pipe.wait() == 1
        assert query(pipe_ledger, "SELECT count(*) FROM inputs") == [(1,)]
        assert "stdout write failed" in pipe.stderr.read().decode()

        for option in ("--feed-idle-timeout", "--feed-message-timeout", "--status-interval"):
            for value in ("-1", "no"):
                invoke(base(root / "invalid.sqlite") + ["--feed", feed, option, value], 1)
        for value in ("0", "301"):
            invoke(base(root / "invalid.sqlite") + ["--feed", feed, "--status-interval", value], 1)
        for value in ("abc", "-1", str(1 << 64)):
            invalid = root / f"invalid-connect-{value}.sqlite"
            invoke(base(invalid) + ["--feed-url", f"http://{endpoint}/slow-http",
                "--allow-insecure-http", "--feed-connect-timeout", value], 1,
                error="pineforge-live: --feed-connect-timeout requires nonnegative integer seconds")
            assert not invalid.exists()
        long_max = (1 << (ctypes.sizeof(ctypes.c_long) * 8 - 1)) - 1
        for scheme in ("http", "ws"):
            for value in (str(long_max // 1000 + 1), str((1 << 64) - 1)):
                invalid = root / f"{scheme}-invalid-connect-{value}.sqlite"
                invoke(base(invalid) + ["--feed-url", f"{scheme}://{endpoint}/idle-ws",
                    "--allow-insecure-http", "--feed-connect-timeout", value], 1,
                    error="pineforge-live: --feed-connect-timeout exceeds milliseconds range for network feeds")
                assert not invalid.exists()
            invalid = root / f"{scheme}-unordered-connect.sqlite"
            invoke(base(invalid) + ["--feed-url", f"{scheme}://{endpoint}/idle-ws",
                "--allow-insecure-http", "--feed-connect-timeout", "7",
                "--feed-message-timeout", "5"], 1,
                error="pineforge-live: --feed-connect-timeout exceeds the nonzero feed total timeout")
            assert not invalid.exists()
        for name, source in (("file", feed), ("stdin", "-")):
            for value in ("0", "7", str((1 << 64) - 1)):
                ledger = root / f"{name}-ignored-connect-{value}.sqlite"
                result = json.loads(invoke(base(ledger) + ["--feed", source,
                    "--feed-connect-timeout", value], stdin=batch if source == "-" else None))
                assert result["inputs_committed"] == 1 and result["inputs_processed"] == 1
                assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
        print("PASS feed connect rejects bad values and unordered bounds; files and stdin ignore it", flush=True)
        for option in ("--feed-idle-timeout", "--feed-message-timeout"):
            for value in ("0", "301", str((1 << 64) - 1)):
                ledger = root / f"stdin-{option[2:]}-{value}.sqlite"
                # Exceed the read buffer without a newline so message=0 and
                # large bounds also exercise an incomplete stdin message.
                result = json.loads(invoke(base(ledger) + [option, value, "--feed", "-"],
                    stdin=" " * 65536 + batch))
                assert result["inputs_committed"] == 1 and result["inputs_processed"] == 1
                assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
            long_max = (1 << (ctypes.sizeof(ctypes.c_long) * 8 - 1)) - 1
            for scheme in ("http", "ws"):
                for value in ("0", "301", str(long_max // 1000)):
                    ledger = root / f"{scheme}-{option[2:]}-{value}.sqlite"
                    url, source = network_source(f"{option[2:]}-{value}", scheme)
                    source["send_input"].set()
                    source["release"].set()
                    result = json.loads(invoke(base(ledger) + [option, value, "--feed-url", url,
                        "--allow-insecure-http", "--feed-connect-timeout", "3", "--max-events", "1"]))
                    assert result["inputs_committed"] == 1 and result["inputs_processed"] == 1
                    assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
                for value in (str(long_max // 1000 + 1), str((1 << 64) - 1)):
                    invalid = root / f"{scheme}-{option[2:]}-{value}.sqlite"
                    invoke(base(invalid) + [option, value, "--feed-url", f"{scheme}://{endpoint}/idle-ws",
                        "--allow-insecure-http"], 1,
                        error=f"pineforge-live: {option} exceeds milliseconds range for network feeds")
                    assert not invalid.exists()
            for value in ("0", "301"):
                invoke(base(root / "invalid.sqlite") + ["--feed", feed, option, value], 1,
                    error=f"pineforge-live: {option} must be 1..300 seconds for file feeds")
        process, ledger, health = start("idle", ["--feed-idle-timeout", "1", "--feed-message-timeout", "3"])
        finish(process, 1, stop=False)
        assert status(health)["state"] == "failed"
        assert status(health)["readiness"]["no_unhealed_input_gap"]
        process, ledger, health = start("assembly", ["--feed-idle-timeout", "3", "--feed-message-timeout", "1"])
        process.stdin.write("{")
        process.stdin.flush()
        finish(process, 1, stop=False)
        for path in ("idle-ws", "partial", "slow-http"):
            scheme = "http" if path == "slow-http" else "ws"
            idle, message = ("3", "1") if path == "partial" else ("1", "2")
            invoke(base(root / (path + ".sqlite")) + ["--feed-url", f"{scheme}://{endpoint}/{path}",
                "--allow-insecure-http", "--feed-idle-timeout", idle, "--feed-message-timeout", message], 1,
                error=None if scheme == "http" else
                    "pineforge-live: native WebSocket idle or message timeout; 0 actions not sent")
        subscription = root / "network-subscription.json"
        subscription.write_text('{"subscribe":"TEST:MOCK"}')
        for scheme in ("http", "ws"):
            name = "default-silence-" + scheme
            ledger, health = root / (name + ".sqlite"), root / (name + ".status.json")
            url, source = network_source(name, scheme, prefix_bytes=1)
            options = ["--check"] if scheme == "http" else ["--subscribe", subscription]
            if scheme == "ws":
                source["subscription"] = subscription.read_bytes()
            process = subprocess.Popen([runner] + list(map(str, base(ledger) + [
                "--feed-url", url, "--allow-insecure-http", "--status-file", health,
                "--status-interval", "1"] + options)), stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, text=True)
            children.append(process)
            assert source["started"].wait(hang_guard_seconds), (name, "feed never connected")
            if scheme == "ws":
                assert source["received_subscription"] == (0x81, source["subscription"])
            wait_for(lambda: health.exists() and status(health)["state"] == "running",
                timeout=hang_guard_seconds)
            assert status(health)["metrics"]["feed_idle_ms"] is None
            source["send_input"].set()
            assert source["prefix_sent"].wait(hang_guard_seconds), (name, "prefix was not sent")
            first_idle = wait_for(lambda: feed_idle_sample(health), timeout=hang_guard_seconds)[0]
            # Named sender stimulus: silence exceeds the former 15-second default.
            time.sleep(network_silence_stimulus_seconds)
            assert process.poll() is None, (name, "default deadline ended intake", process.poll())
            second_idle = status(health)["metrics"]["feed_idle_ms"]
            assert type(second_idle) is int and second_idle > first_idle, (
                name, "arrival age did not grow during silence", first_idle, second_idle)
            assert query(ledger, "SELECT count(*) FROM inputs") == [(0,)]
            source["release"].set()
            output = finish(process, code=0 if scheme == "http" else 1, stop=False,
                timeout=hang_guard_seconds)
            if scheme == "http":
                result = json.loads(output)
                assert result["inputs_committed"] == 1 and result["inputs_processed"] == 1
            assert query(ledger, "SELECT count(*) FROM inputs") == [(1,)]
            assert status(health)["state"] == ("stopped" if scheme == "http" else "failed")
            assert type(status(health)["metrics"]["feed_idle_ms"]) is int
            print(f"PASS {name}: partial input, growing arrival age, server closure ends intake", flush=True)

        url, source = network_source("zero-idle-bounded-message", "ws")
        health = root / "zero-idle-bounded-message.status.json"
        process = subprocess.Popen([runner] + list(map(str, base(root / "zero-idle-bounded-message.sqlite") + [
            "--feed-url", url, "--allow-insecure-http", "--status-file", health,
            "--feed-idle-timeout", "0", "--feed-message-timeout", "1"])),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        children.append(process)
        assert source["started"].wait(hang_guard_seconds), "zero-idle feed never connected"
        wait_for(lambda: health.exists() and status(health)["state"] == "running",
            timeout=hang_guard_seconds)
        zero_idle_stimulus_seconds = 3
        time.sleep(zero_idle_stimulus_seconds)
        assert process.poll() is None, ("zero idle fell back to the message deadline", process.poll())
        assert status(health)["metrics"]["feed_idle_ms"] is None
        finish(process, timeout=hang_guard_seconds)
        source["send_input"].set()
        source["release"].set()
        print("PASS WebSocket zero idle remains unlimited with an explicit message deadline; supervisor stops intake", flush=True)

        keepalive_health = root / "keepalive.status.json"
        keepalive_command = base(root / "keepalive.sqlite") + ["--feed-url", f"ws://{endpoint}/keepalive",
            "--allow-insecure-http", "--feed-idle-timeout", "5", "--feed-message-timeout", "1",
            "--status-file", keepalive_health, "--max-events", "1"]
        process = subprocess.Popen([runner] + list(map(str, keepalive_command)),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        children.append(process)
        keepalive_started.wait()
        initial = wait_for(lambda: status(keepalive_health)["liveness"]["control_loop_heartbeat_ms"])
        wait_for(lambda: status(keepalive_health)["liveness"]["control_loop_heartbeat_ms"] >= initial + 6000)
        assert process.poll() is None and status(keepalive_health)["metrics"]["committed_input"] == 0
        keepalive_release.set()
        result = json.loads(finish(process, stop=False))
        assert result["inputs_committed"] == 1
        print("PASS deadline bounds, stdin/HTTP/WS idle, fragmented assembly and event-gated PONG keepalive", flush=True)

        health = root / "budget.status.json"
        ledger = root / "budget.sqlite"
        invoke(base(ledger) + ["--feed", root / "empty.jsonl"], 1)
        (root / "empty.jsonl").write_text("")
        invoke(base(ledger) + ["--feed", root / "empty.jsonl"])
        budget = ledger.stat().st_size + 65536
        process, ledger, health = start("budget", ["--max-ledger-bytes", str(budget)])
        long_events = [{"type": "bar", "bar": {"ts_open": index * 180000, "o": 100 + index,
            "h": 102 + index, "l": 99 + index, "c": 101 + index, "v": 4, "trade_count": 4}}
            for index in range(1, 301)]
        large_batch = json.dumps({"type": "batch", "events": long_events}) + "\n"
        process.stdin.write(large_batch + json.dumps({"type": "time", "ts": 301 * 180000}) + "\n")
        process.stdin.flush()
        finish(process, 3, stop=False)
        assert query(ledger, "SELECT count(*) FROM inputs") == [(0,)]
        assert export(ledger)["input_cursor"] == 0
        assert status(health)["state"] == "storage_budget" and not status(health)["readiness"]["storage_below_budget"]
        invoke(["probe", "--status-file", health, "--max-age", "2", "--ready"], 1)
        before = invoke(["report", "--ledger", ledger])
        invoke(base(ledger) + ["--feed", feed, "--max-ledger-bytes", "1", "--status-file", health], 3)
        assert invoke(["report", "--ledger", ledger]) == before
        print("PASS storage budget refuses a whole message before growth and preserves the committed report", flush=True)
finally:
    receiver_release.set()
    keepalive_release.set()
    for source in network_feeds.values():
        source["send_input"].set()
        source["release"].set()
    for process in children:
        if process.poll() is None:
            process.terminate()
            process.communicate()
    server.shutdown()
    server.server_close()
