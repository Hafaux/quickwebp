"""Portable host, build, CPU timer, and peak RSS collection (macOS, Linux, Windows)."""

from __future__ import annotations

import ctypes
import hashlib
import os
import platform
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

try:
    import resource
except ImportError:  # pragma: no cover - Windows
    resource = None  # type: ignore[assignment]


def _sha256_file(path: Path) -> tuple[str | None, int | None]:
    try:
        h = hashlib.sha256()
        size = 0
        with path.open("rb") as fh:
            while chunk := fh.read(1 << 16):
                h.update(chunk)
                size += len(chunk)
        return h.hexdigest(), size
    except OSError:
        return None, None


def _run_short_cmd(cmd: list[str], timeout: float = 2.0) -> str | None:
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        if proc.returncode == 0:
            text = proc.stdout.strip()
            return text or None
    except (OSError, subprocess.SubprocessError):
        pass
    return None


def peak_rss_bytes() -> tuple[int | None, str | None, str | None]:
    """Return (peak_rss_bytes, metric_kind, skipped_reason) for the current process."""
    if sys.platform == "win32":
        try:
            return _win32_peak_working_set_bytes(), "win32_peak_working_set_bytes", None
        except Exception as exc:  # pragma: no cover - Windows only
            return None, None, f"Win32 GetProcessMemoryInfo unavailable: {exc}"

    if resource is None:
        return None, None, f"resource module unavailable on {sys.platform}"

    try:
        raw = int(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss)
    except Exception as exc:
        return None, None, f"resource.getrusage failed: {exc}"

    if raw <= 0:
        return None, None, "ru_maxrss returned non-positive value"

    if sys.platform == "darwin":
        return raw, "ru_maxrss_bytes", None
    # Linux, FreeBSD, OpenBSD, NetBSD, Solaris report ru_maxrss in KiB.
    return raw * 1024, "ru_maxrss_kib_x1024", None


def _win32_peak_working_set_bytes() -> int:  # pragma: no cover - Windows only
    class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("cb", ctypes.c_uint32),
            ("PageFaultCount", ctypes.c_uint32),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
        ]

    kernel32 = ctypes.windll.kernel32
    get_current_process = kernel32.GetCurrentProcess
    get_current_process.restype = ctypes.c_void_p

    fn = getattr(kernel32, "K32GetProcessMemoryInfo", None)
    if fn is None:
        fn = ctypes.windll.psapi.GetProcessMemoryInfo
    fn.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(PROCESS_MEMORY_COUNTERS),
        ctypes.c_uint32,
    ]
    fn.restype = ctypes.c_int

    counters = PROCESS_MEMORY_COUNTERS()
    counters.cb = ctypes.sizeof(counters)
    if not fn(get_current_process(), ctypes.byref(counters), counters.cb):
        raise ctypes.WinError()
    return int(counters.PeakWorkingSetSize)


def process_cpu_ns() -> tuple[int | None, str | None, str | None]:
    """Return cumulative process CPU time in ns across all threads."""
    try:
        return time.process_time_ns(), "time.process_time_ns", None
    except Exception as exc:
        if resource is not None:
            try:
                usage = resource.getrusage(resource.RUSAGE_SELF)
                ns = int(round((usage.ru_utime + usage.ru_stime) * 1e9))
                return ns, "rusage_utime_plus_stime", None
            except Exception as r_exc:
                return (
                    None,
                    None,
                    f"process_time_ns and getrusage failed: {exc}; {r_exc}",
                )
        return None, None, f"process_time_ns unavailable: {exc}"


def _cpu_model_and_physical_cores() -> tuple[str | None, int | None]:
    model: str | None = None
    physical: int | None = None

    if sys.platform == "darwin":
        model = _run_short_cmd(["sysctl", "-n", "machdep.cpu.brand_string"])
        raw_phys = _run_short_cmd(["sysctl", "-n", "hw.physicalcpu"])
        if raw_phys and raw_phys.isdigit():
            physical = int(raw_phys)
        return model, physical

    if sys.platform.startswith("linux"):
        cpuinfo = Path("/proc/cpuinfo")
        if cpuinfo.is_file():
            try:
                text = cpuinfo.read_text(encoding="utf-8", errors="replace")
                core_pairs: set[tuple[str, str]] = set()
                phys_id: str | None = None
                core_id: str | None = None
                for line in text.splitlines():
                    if not line.strip():
                        if phys_id is not None and core_id is not None:
                            core_pairs.add((phys_id, core_id))
                        phys_id = None
                        core_id = None
                        continue
                    if ":" not in line:
                        continue
                    key, val = (part.strip() for part in line.split(":", 1))
                    if model is None and key in ("model name", "Model", "Hardware"):
                        model = val
                    elif key == "physical id":
                        phys_id = val
                    elif key == "core id":
                        core_id = val
                if phys_id is not None and core_id is not None:
                    core_pairs.add((phys_id, core_id))
                if core_pairs:
                    physical = len(core_pairs)
            except OSError:
                pass
        if model is None:
            model = platform.processor() or None
        return model, physical

    if sys.platform == "win32":  # pragma: no cover - Windows only
        try:
            import winreg

            with winreg.OpenKey(
                winreg.HKEY_LOCAL_MACHINE,
                r"HARDWARE\DESCRIPTION\System\CentralProcessor\0",
            ) as key:
                value, _ = winreg.QueryValueEx(key, "ProcessorNameString")
                if isinstance(value, str) and value.strip():
                    model = value.strip()
        except OSError:
            pass
        if model is None:
            model = platform.processor() or None
        return model, None

    return platform.processor() or None, None


def _total_ram_bytes() -> int | None:
    if sys.platform == "darwin":
        raw = _run_short_cmd(["sysctl", "-n", "hw.memsize"])
        if raw and raw.isdigit():
            return int(raw)
        return None

    if sys.platform.startswith("linux"):
        meminfo = Path("/proc/meminfo")
        if meminfo.is_file():
            try:
                for line in meminfo.read_text(
                    encoding="utf-8", errors="replace"
                ).splitlines():
                    if line.startswith("MemTotal:"):
                        parts = line.split()
                        if len(parts) >= 2 and parts[1].isdigit():
                            return int(parts[1]) * 1024
            except OSError:
                pass
        return None

    if sys.platform == "win32":  # pragma: no cover - Windows only
        try:

            class MEMORYSTATUSEX(ctypes.Structure):
                _fields_ = [
                    ("dwLength", ctypes.c_uint32),
                    ("dwMemoryLoad", ctypes.c_uint32),
                    ("ullTotalPhys", ctypes.c_uint64),
                    ("ullAvailPhys", ctypes.c_uint64),
                    ("ullTotalPageFile", ctypes.c_uint64),
                    ("ullAvailPageFile", ctypes.c_uint64),
                    ("ullTotalVirtual", ctypes.c_uint64),
                    ("ullAvailVirtual", ctypes.c_uint64),
                    ("ullAvailExtendedVirtual", ctypes.c_uint64),
                ]

            stat = MEMORYSTATUSEX()
            stat.dwLength = ctypes.sizeof(stat)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(stat)):
                return int(stat.ullTotalPhys)
        except Exception:
            pass
    return None


def collect_host_info() -> dict[str, Any]:
    """Collect portable OS, hardware, and Python metadata without leaking user paths."""
    cpu_model, physical_cpus = _cpu_model_and_physical_cores()
    _, rss_kind, rss_err = peak_rss_bytes()
    _, cpu_kind, cpu_err = process_cpu_ns()
    return {
        "os_system": platform.system(),
        "os_release": platform.release(),
        "os_version": platform.version(),
        "os_platform": platform.platform(),
        "machine": platform.machine(),
        "pointer_bits": ctypes.sizeof(ctypes.c_void_p) * 8,
        "cpu_model": cpu_model,
        "logical_cpus": os.cpu_count(),
        "physical_cpus": physical_cpus,
        "total_ram_bytes": _total_ram_bytes(),
        "python": {
            "version": platform.python_version(),
            "implementation": platform.python_implementation(),
            "compiler": platform.python_compiler(),
        },
        "measurement_capabilities": {
            "rss_metric": rss_kind,
            "rss_unavailable_reason": rss_err,
            "cpu_metric": cpu_kind,
            "cpu_unavailable_reason": cpu_err,
        },
    }


def _collect_git_info(repo_dir: Path) -> dict[str, Any]:
    commit = _run_short_cmd(["git", "-C", str(repo_dir), "rev-parse", "HEAD"])
    if not commit:
        return {"available": False, "commit": None, "short_commit": None, "dirty": None}
    status = _run_short_cmd(["git", "-C", str(repo_dir), "status", "--porcelain"])
    return {
        "available": True,
        "commit": commit,
        "short_commit": commit[:12],
        "dirty": bool(status),
    }


def collect_build_info(
    quickwebp_mod: Any,
    pillow_info: dict[str, Any],
    numpy_version: str | None,
) -> dict[str, Any]:
    """Collect build, binary hash, git, and optional library version metadata."""
    mod_file_raw = getattr(quickwebp_mod, "__file__", None)
    mod_path = Path(mod_file_raw).resolve() if mod_file_raw else None
    mod_sha, mod_size = _sha256_file(mod_path) if mod_path else (None, None)

    lib_raw = getattr(quickwebp_mod, "_library", None)
    lib_path = Path(lib_raw).resolve() if lib_raw else None
    lib_sha, lib_size = (
        _sha256_file(lib_path) if lib_path and lib_path.is_file() else (None, None)
    )

    isa_hint: str | None = None
    if lib_path is not None:
        parent_name = lib_path.parent.name.lower()
        if parent_name in ("x86-64-v2", "x86-64-v3"):
            isa_hint = "ssse3" if parent_name == "x86-64-v2" else "avx2"
        elif parent_name in ("avx2", "ssse3"):
            isa_hint = parent_name
        elif lib_path.suffix.lower() == ".dll":
            isa_hint = "baseline-sse2-or-single"

    git_root = mod_path.parent if mod_path else Path.cwd()
    return {
        "quickwebp": {
            "module_name": mod_path.name if mod_path else None,
            "module_sha256": mod_sha,
            "module_size_bytes": mod_size,
            "version": getattr(quickwebp_mod, "__version__", None),
            "native_library_name": lib_path.name if lib_path else None,
            "native_library_isa_hint": isa_hint,
            "native_library_sha256": lib_sha,
            "native_library_size_bytes": lib_size,
        },
        "git": _collect_git_info(git_root),
        "pillow": pillow_info,
        "numpy": {
            "available": numpy_version is not None,
            "version": numpy_version,
        },
    }
