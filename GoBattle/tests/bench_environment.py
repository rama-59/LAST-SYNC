"""負荷試験中の環境観測。追加パッケージを使わず、原本は試行後に書き出す。"""
import ctypes
from ctypes import wintypes
import datetime
import os
from pathlib import Path
import re
import subprocess
import threading
import time


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


class WindowsProcesses:
    def __init__(self):
        class Entry(ctypes.Structure):
            _fields_ = [("size", wintypes.DWORD), ("usage", wintypes.DWORD),
                        ("pid", wintypes.DWORD), ("heap", ctypes.c_size_t),
                        ("module", wintypes.DWORD), ("threads", wintypes.DWORD),
                        ("parent", wintypes.DWORD), ("priority", wintypes.LONG),
                        ("flags", wintypes.DWORD), ("name", wintypes.WCHAR * 260)]
        self.Entry = Entry
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        signatures = {
            "CreateToolhelp32Snapshot": ([wintypes.DWORD, wintypes.DWORD], wintypes.HANDLE),
            "Process32FirstW": ([wintypes.HANDLE, ctypes.POINTER(Entry)], wintypes.BOOL),
            "Process32NextW": ([wintypes.HANDLE, ctypes.POINTER(Entry)], wintypes.BOOL),
            "OpenProcess": ([wintypes.DWORD, wintypes.BOOL, wintypes.DWORD], wintypes.HANDLE),
            "CloseHandle": ([wintypes.HANDLE], wintypes.BOOL),
            "GetProcessTimes": ([wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4, wintypes.BOOL),
        }
        for name, (arguments, result) in signatures.items():
            function = getattr(self.kernel, name)
            function.argtypes, function.restype = arguments, result

    def snapshot(self):
        result, inaccessible = {}, 0
        handle = self.kernel.CreateToolhelp32Snapshot(2, 0)
        if handle == ctypes.c_void_p(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            entry = self.Entry()
            entry.size = ctypes.sizeof(entry)
            present = self.kernel.Process32FirstW(handle, ctypes.byref(entry))
            while present:
                if entry.pid != 0:  # IdleはCPU負荷に含めない。
                    process = self.kernel.OpenProcess(0x1000, False, entry.pid)
                    if process:
                        try:
                            stamps = [wintypes.FILETIME() for _ in range(4)]
                            if self.kernel.GetProcessTimes(process, *[ctypes.byref(stamp) for stamp in stamps]):
                                ticks = [(stamp.dwHighDateTime << 32) | stamp.dwLowDateTime for stamp in stamps]
                                result[entry.pid] = {"pid": entry.pid, "name": entry.name,
                                                     "identity": ticks[0], "cpu_seconds": (ticks[2] + ticks[3]) / 1e7}
                            else:
                                inaccessible += 1
                        finally:
                            self.kernel.CloseHandle(process)
                    else:
                        inaccessible += 1
                present = self.kernel.Process32NextW(handle, ctypes.byref(entry))
        finally:
            self.kernel.CloseHandle(handle)
        return result, inaccessible


class LinuxProcesses:
    def snapshot(self):
        result, inaccessible = {}, 0
        frequency = os.sysconf("SC_CLK_TCK")
        for directory in Path("/proc").iterdir():
            if not directory.name.isdigit():
                continue
            try:
                raw = (directory / "stat").read_text()
                start, end = raw.index("("), raw.rindex(")")
                fields = raw[end + 2:].split()
                pid = int(directory.name)
                result[pid] = {"pid": pid, "name": raw[start + 1:end], "identity": int(fields[19]),
                               "cpu_seconds": (int(fields[11]) + int(fields[12])) / frequency}
            except (OSError, ValueError, IndexError):
                inaccessible += 1
        return result, inaccessible


def cpu_deltas(previous, current, elapsed, logical_cpus):
    """100%を全論理CPU使用とする。PID再利用・初回観測は差分を作らない。"""
    rows = []
    if elapsed <= 0:
        return rows
    for pid, sample in current.items():
        before = previous.get(pid)
        if before is None:
            continue
        if before["identity"] != sample["identity"]:
            continue
        seconds = sample["cpu_seconds"] - before["cpu_seconds"]
        if seconds < 0:
            continue
        rows.append({"pid": pid, "name": sample["name"],
                     "cpu_percent_machine": 100 * seconds / elapsed / logical_cpus,
                     "cpu_seconds_delta": seconds})
    return sorted(rows, key=lambda row: (-row["cpu_percent_machine"], row["pid"]))


class ProcessMonitor:
    def __init__(self, interval=3):
        self.interval = interval
        self.samples, self.errors = [], []
        self.stop_event = threading.Event()
        self.source = WindowsProcesses() if os.name == "nt" else LinuxProcesses()
        self.thread = threading.Thread(target=self._run, name="benchmark-process-monitor", daemon=True)

    def start(self):
        self.started = time.monotonic()
        self.thread.start()

    def _run(self):
        previous, previous_at = {}, None
        while True:
            started = time.monotonic()
            try:
                current, inaccessible = self.source.snapshot()
                now = time.monotonic()
                if previous_at is not None:
                    rows = cpu_deltas(previous, current, now - previous_at, os.cpu_count() or 1)
                    self.samples.append({"utc": utc_now(), "since_monitor_start_seconds": now - self.started,
                                         "interval_seconds": now - previous_at,
                                         "collection_ms": (now - started) * 1000,
                                         "observed_processes": len(current), "inaccessible_processes": inaccessible,
                                         "top5": rows[:5],
                                         "benchmark_processes": [row for row in rows if row["name"].lower().startswith(("gobattle", "loadbot"))]})
                previous, previous_at = current, now
            except Exception as error:
                self.errors.append({"utc": utc_now(), "error": str(error)})
            if self.stop_event.wait(max(0.01, self.interval - (time.monotonic() - started))):
                return

    def stop(self):
        self.stop_event.set()
        self.thread.join(timeout=10)
        if self.thread.is_alive():
            raise RuntimeError("process monitor did not stop")
        return {"interval_seconds": self.interval,
                "cpu_percent_definition": "100% = all logical CPUs; CPU time delta / wall interval / logical CPU count",
                "limitations": "Unreadable/exited/new processes omitted; 3-second averages do not identify sub-tick scheduling stalls.",
                "samples": self.samples, "errors": self.errors}


def environment_snapshot():
    result = {"utc": utc_now(), "power_plan": {"status": "unavailable"},
              "onedrive": {"sync_state": "unknown", "reason": "No supported sync-state API queried; running does not mean idle or syncing."}}
    if os.name != "nt":
        return result
    try:
        power = subprocess.run(["powercfg", "/getactivescheme"], capture_output=True, text=True,
                               encoding=f"cp{ctypes.windll.kernel32.GetOEMCP()}", errors="replace", timeout=10,
                               creationflags=subprocess.CREATE_NO_WINDOW)
        result["power_plan"] = {"exit_code": power.returncode, "stdout": power.stdout.strip(), "stderr": power.stderr.strip()}
        guid = re.search(r"[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}", power.stdout)
        if guid:
            result["power_plan"]["guid"] = guid.group(0).lower()
    except (OSError, subprocess.TimeoutExpired) as error:
        result["power_plan"] = {"status": "unavailable", "reason": str(error)}
    try:
        processes, _ = WindowsProcesses().snapshot()
        result["onedrive"]["processes"] = [{"pid": row["pid"], "name": row["name"]} for row in processes.values()
                                          if row["name"].lower() == "onedrive.exe"]
    except OSError as error:
        result["onedrive"]["process_query_error"] = str(error)
    result["onedrive"]["configured_roots"] = {name: os.environ[name] for name in ("OneDrive", "OneDriveConsumer", "OneDriveCommercial") if name in os.environ}
    return result
