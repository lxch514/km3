"""Bounded, asynchronous UI event log; never performs disk IO in record()."""
import datetime
import json
import queue
import threading
import time
import uuid
from pathlib import Path


class SessionLog:
    def __init__(self, directory, metadata, queue_size=1024, max_bytes=10 * 1024 * 1024, max_files=5):
        if queue_size < 1 or max_bytes < 1 or max_files < 1:
            raise ValueError("queue_size, max_bytes and max_files must be positive")
        self.directory = Path(directory)
        self.session_id = uuid.uuid4().hex
        self.max_bytes, self.max_files = max_bytes, max_files
        self._queue = queue.Queue(queue_size)
        self._lock = threading.Lock()
        self._closing = threading.Event()
        self._accepted = self._written = self._dropped = self._errors = self._failed = 0
        self._last_error = None
        self._seq = 0
        self._thread = threading.Thread(target=self._run, name="lift-session-log", daemon=True)
        self._thread.start()
        defaults = {k: "unknown" for k in ("source_sha", "config_sha", "abi", "mock", "members", "units", "paths")}
        if isinstance(metadata, dict):
            defaults.update(metadata)
        else:
            self._error("metadata must be a dict")
        self.record("session_metadata", metadata=defaults)

    def _error(self, message):
        with self._lock:
            self._errors += 1
            self._last_error = str(message)

    def record(self, event, **fields):
        """Return True only if queued. Invalid JSON and full/closed queue are visible in status."""
        try:
            if not isinstance(event, str) or not event:
                raise ValueError("event must be a nonempty string")
            reserved = {"schema", "wall_utc", "mono_ns", "session_id", "event_seq", "event"}
            if reserved.intersection(fields):
                raise ValueError("fields contain reserved keys")
            with self._lock:
                if self._closing.is_set():
                    self._dropped += 1
                    self._last_error = "logger closed"
                    return False
                seq = self._seq + 1
                row = dict(schema=1, wall_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                           mono_ns=time.monotonic_ns(), session_id=self.session_id, event_seq=seq,
                           event=event, **fields)
                try:
                    encoded = (json.dumps(row, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n").encode("utf-8")
                    if len(encoded) > self.max_bytes:
                        raise ValueError("event exceeds max_bytes")
                    self._queue.put_nowait(encoded)
                except queue.Full:
                    self._dropped += 1
                    self._last_error = "queue full"
                    return False
                self._seq = seq
                self._accepted += 1
                return True
        except Exception as exc:
            with self._lock:
                self._dropped += 1
                self._errors += 1
                self._last_error = "%s: %s" % (type(exc).__name__, exc)
            return False

    def status(self):
        with self._lock:
            return dict(accepted=self._accepted, written=self._written, dropped=self._dropped,
                        errors=self._errors, failed=self._failed, last_error=self._last_error,
                        pending=self._accepted - self._written - self._failed, closed=self._closing.is_set(),
                        worker_alive=self._thread.is_alive())

    def close(self, timeout=1.0):
        with self._lock:
            self._closing.set()
        self._thread.join(max(0.0, timeout))
        return self.status()

    def _run(self):
        path = self.directory / "ui-events.jsonl"
        while not self._closing.is_set() or not self._queue.empty():
            try:
                encoded = self._queue.get(timeout=0.05)
            except queue.Empty:
                continue
            try:
                self.directory.mkdir(parents=True, exist_ok=True)
                if json.loads(encoded)["event"] == "session_metadata":
                    (self.directory / "ui-session.json").write_bytes(encoded)
                size = path.stat().st_size if path.exists() else 0
                if size + len(encoded) > self.max_bytes:
                    for index in range(self.max_files - 1, 0, -1):
                        source = path if index == 1 else path.with_name(path.name + "." + str(index - 1))
                        target = path.with_name(path.name + "." + str(index))
                        if source.exists():
                            source.replace(target)
                    if self.max_files == 1 and path.exists():
                        path.unlink()
                with path.open("ab") as stream:
                    stream.write(encoded)
                with self._lock:
                    self._written += 1
            except Exception as exc:
                with self._lock:
                    self._dropped += 1
                    self._errors += 1
                    self._last_error = "%s: %s" % (type(exc).__name__, exc)
                    self._failed += 1
            finally:
                self._queue.task_done()
