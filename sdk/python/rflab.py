"""
RF Lab Python 3 ctypes SDK wrapper around rflab_core.dll.

Usage:
    from rflab import RfLabSession, RfLabRole

    with RfLabSession(profiles_dir="profiles") as lab:
        lab.start_virtual_bench(0)
        resources = lab.discover_resources()
        ...
"""

from __future__ import annotations

import ctypes
import ctypes.util
import json
import math
import os
import sys
import tempfile
from enum import IntEnum
from pathlib import Path
from typing import Any


class RfLabStatus(IntEnum):
    """Status codes matching rflab_status_t in sdk/rflab_capi.h."""

    OK = 0
    ERR_INVALID_ARGUMENT = 1
    ERR_NOT_FOUND = 2
    ERR_NOT_CONNECTED = 3
    ERR_TIMEOUT = 4
    ERR_TRANSPORT_IO = 5
    ERR_PROTOCOL = 6
    ERR_INSTRUMENT = 7
    ERR_CAPABILITY = 8
    ERR_CAL_REQUIRED = 9
    ERR_CAL_ERROR = 10
    ERR_TIMING_VIOLATION = 11
    ERR_SAFETY_INTERLOCK = 12
    ERR_ABORTED = 13
    ERR_DLL_LOAD_FAILED = 14
    ERR_PARSE = 15
    ERR_INTERNAL = 16


class RfLabRole(IntEnum):
    """Instrument role identifiers matching rflab_role_t in sdk/rflab_capi.h."""

    SOURCE = 0
    PIN_SENSOR = 1
    POUT_SENSOR = 2
    BIAS_SUPPLY = 3
    PULSE_TIMING = 4
    VNA = 5
    SPECTRUM_ANALYZER = 6
    SWITCH_MATRIX = 7


class RfLabError(RuntimeError):
    """Base exception raised on any non-zero RF Lab C API status code."""

    def __init__(self, status: RfLabStatus | int, message: str) -> None:
        self.status = RfLabStatus(status) if status in RfLabStatus._value2member_map_ else status
        self.message = message
        label = self.status.name if isinstance(self.status, RfLabStatus) else str(self.status)
        super().__init__(f"[{label}] {message}")


class RfLabInvalidArgumentError(RfLabError):
    pass


class RfLabNotFoundError(RfLabError):
    pass


class RfLabNotConnectedError(RfLabError):
    pass


class RfLabTimeoutError(RfLabError):
    pass


class RfLabTransportError(RfLabError):
    pass


class RfLabCapabilityError(RfLabError):
    pass


class RfLabCalibrationError(RfLabError):
    pass


class RfLabTimingViolationError(RfLabError):
    pass


class RfLabSafetyInterlockError(RfLabError):
    pass


class RfLabAbortedError(RfLabError):
    pass


class RfLabPluginError(RfLabError):
    pass


class RfLabParseError(RfLabError):
    pass


_ERROR_MAP: dict[int, type[RfLabError]] = {
    RfLabStatus.ERR_INVALID_ARGUMENT: RfLabInvalidArgumentError,
    RfLabStatus.ERR_NOT_FOUND: RfLabNotFoundError,
    RfLabStatus.ERR_NOT_CONNECTED: RfLabNotConnectedError,
    RfLabStatus.ERR_TIMEOUT: RfLabTimeoutError,
    RfLabStatus.ERR_TRANSPORT_IO: RfLabTransportError,
    RfLabStatus.ERR_CAPABILITY: RfLabCapabilityError,
    RfLabStatus.ERR_CAL_REQUIRED: RfLabCalibrationError,
    RfLabStatus.ERR_CAL_ERROR: RfLabCalibrationError,
    RfLabStatus.ERR_TIMING_VIOLATION: RfLabTimingViolationError,
    RfLabStatus.ERR_SAFETY_INTERLOCK: RfLabSafetyInterlockError,
    RfLabStatus.ERR_ABORTED: RfLabAbortedError,
    RfLabStatus.ERR_DLL_LOAD_FAILED: RfLabPluginError,
    RfLabStatus.ERR_PARSE: RfLabParseError,
}


class _RfLabSessionHandle(ctypes.Structure):
    pass


_SessionPtr = ctypes.POINTER(_RfLabSessionHandle)


def _validate_role(role: RfLabRole | int) -> int:
    if isinstance(role, bool) or not isinstance(role, (int, RfLabRole)):
        raise RfLabInvalidArgumentError(
            RfLabStatus.ERR_INVALID_ARGUMENT,
            f"Invalid role type: {role!r}",
        )
    role_int = int(role)
    if role_int < int(RfLabRole.SOURCE) or role_int > int(RfLabRole.SWITCH_MATRIX):
        raise RfLabInvalidArgumentError(
            RfLabStatus.ERR_INVALID_ARGUMENT,
            f"Role ordinal out of range [{int(RfLabRole.SOURCE)}, {int(RfLabRole.SWITCH_MATRIX)}]: {role_int}",
        )
    return role_int


def _candidate_lib_names() -> tuple[str, ...]:
    if sys.platform == "win32":
        return ("rflab_core.dll",)
    if sys.platform == "darwin":
        return ("librflab_core.dylib", "rflab_core.dylib")
    return ("librflab_core.so", "rflab_core.so")


def find_rflab_library(explicit_path: str | os.PathLike[str] | None = None) -> Path:
    """Locate rflab_core shared library via explicit path, RFLAB_DLL_PATH, or build/bin."""
    if explicit_path is not None:
        p = Path(explicit_path).expanduser().resolve()
        if not p.is_file():
            raise FileNotFoundError(f"RF Lab library not found at explicit path: {p}")
        return p

    env_path = os.environ.get("RFLAB_DLL_PATH")
    if env_path:
        p = Path(env_path).expanduser().resolve()
        if p.is_file():
            return p
        raise FileNotFoundError(f"RFLAB_DLL_PATH does not exist: {p}")

    repo_root = Path(__file__).resolve().parents[2]
    search_dirs = [
        Path(__file__).resolve().parent,
        repo_root,
        repo_root / "build" / "bin",
        repo_root / "build" / "bin" / "Release",
        repo_root / "build" / "bin" / "Debug",
    ]
    for directory in search_dirs:
        for name in _candidate_lib_names():
            cand = directory / name
            if cand.is_file():
                return cand

    sys_hit = ctypes.util.find_library("rflab_core")
    if sys_hit:
        return Path(sys_hit).resolve()

    raise FileNotFoundError(
        "Could not locate rflab_core.dll. Set RFLAB_DLL_PATH or pass dll_path explicitly."
    )


def _load_cdll(dll_path: str | os.PathLike[str] | None) -> ctypes.CDLL:
    resolved = find_rflab_library(dll_path)
    if sys.platform == "win32":
        lib = ctypes.CDLL(str(resolved), winmode=0x00001100)
    else:
        lib = ctypes.CDLL(str(resolved))

    lib.rflab_version_string.argtypes = []
    lib.rflab_version_string.restype = ctypes.c_char_p

    lib.rflab_session_create.argtypes = [ctypes.c_char_p]
    lib.rflab_session_create.restype = _SessionPtr

    lib.rflab_session_destroy.argtypes = [_SessionPtr]
    lib.rflab_session_destroy.restype = None

    lib.rflab_last_error.argtypes = [_SessionPtr, ctypes.c_char_p, ctypes.c_size_t]
    lib.rflab_last_error.restype = ctypes.c_int32

    lib.rflab_start_virtual_bench.argtypes = [_SessionPtr, ctypes.c_uint16]
    lib.rflab_start_virtual_bench.restype = ctypes.c_int32

    lib.rflab_stop_virtual_bench.argtypes = [_SessionPtr]
    lib.rflab_stop_virtual_bench.restype = ctypes.c_int32

    lib.rflab_discover_resources.argtypes = [
        _SessionPtr,
        ctypes.c_char_p,
        ctypes.c_char_p,
        ctypes.c_size_t,
    ]
    lib.rflab_discover_resources.restype = ctypes.c_int32

    lib.rflab_list_profiles.argtypes = [_SessionPtr, ctypes.c_char_p, ctypes.c_size_t]
    lib.rflab_list_profiles.restype = ctypes.c_int32

    lib.rflab_load_plugin.argtypes = [_SessionPtr, ctypes.c_char_p]
    lib.rflab_load_plugin.restype = ctypes.c_int32

    lib.rflab_assign_role.argtypes = [
        _SessionPtr,
        ctypes.c_int32,
        ctypes.c_char_p,
        ctypes.c_char_p,
    ]
    lib.rflab_assign_role.restype = ctypes.c_int32

    lib.rflab_clear_role.argtypes = [_SessionPtr, ctypes.c_int32]
    lib.rflab_clear_role.restype = ctypes.c_int32

    lib.rflab_scan_capabilities.argtypes = [_SessionPtr, ctypes.c_char_p, ctypes.c_size_t]
    lib.rflab_scan_capabilities.restype = ctypes.c_int32

    lib.rflab_validate_chronograph.argtypes = [
        _SessionPtr,
        ctypes.c_char_p,
        ctypes.c_char_p,
        ctypes.c_size_t,
    ]
    lib.rflab_validate_chronograph.restype = ctypes.c_int32

    lib.rflab_load_calibration_s2p.argtypes = [
        _SessionPtr,
        ctypes.c_int32,
        ctypes.c_char_p,
    ]
    lib.rflab_load_calibration_s2p.restype = ctypes.c_int32

    lib.rflab_run_sweep_json.argtypes = [
        _SessionPtr,
        ctypes.c_char_p,
        ctypes.c_char_p,
        ctypes.c_size_t,
    ]
    lib.rflab_run_sweep_json.restype = ctypes.c_int32

    lib.rflab_emergency_abort.argtypes = [_SessionPtr]
    lib.rflab_emergency_abort.restype = ctypes.c_int32

    return lib


class RfLabSession:
    """Context-managed wrapper around an opaque rflab_session_t handle."""

    _INITIAL_BUF_BYTES = 65536
    _MAX_BUF_BYTES = 32 * 1024 * 1024

    def __init__(
        self,
        profiles_dir: str | os.PathLike[str] | None = None,
        dll_path: str | os.PathLike[str] | None = None,
    ) -> None:
        self._lib = _load_cdll(dll_path)
        encoded_dir = str(profiles_dir).encode("utf-8") if profiles_dir is not None else None
        handle = self._lib.rflab_session_create(encoded_dir)
        if not handle:
            raise RfLabError(
                RfLabStatus.ERR_INTERNAL,
                f"rflab_session_create failed (profiles_dir={profiles_dir!r})",
            )
        self._handle: _SessionPtr | None = handle

    def __enter__(self) -> RfLabSession:
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass

    def close(self) -> None:
        handle = getattr(self, "_handle", None)
        if handle:
            self._lib.rflab_session_destroy(handle)
            self._handle = None

    def _require_handle(self) -> _SessionPtr:
        if not self._handle:
            raise RfLabNotConnectedError(
                RfLabStatus.ERR_NOT_CONNECTED,
                "RfLabSession has already been closed.",
            )
        return self._handle

    def _raise_for_status(self, rc: int) -> None:
        if rc == RfLabStatus.OK:
            return
        msg = self.last_error() or f"C API returned status code {rc}"
        exc_cls = _ERROR_MAP.get(rc, RfLabError)
        raise exc_cls(rc, msg)

    def _call_json_out(self, caller: Any) -> Any:
        cap = self._INITIAL_BUF_BYTES
        while True:
            buf = ctypes.create_string_buffer(cap)
            rc = int(caller(buf, cap))
            if rc == RfLabStatus.OK:
                return json.loads(buf.value.decode("utf-8"))
            err = self.last_error()
            if rc == RfLabStatus.ERR_INVALID_ARGUMENT and "too small" in err.lower():
                if cap >= self._MAX_BUF_BYTES:
                    break
                cap = min(cap * 4, self._MAX_BUF_BYTES)
                continue
            exc_cls = _ERROR_MAP.get(rc, RfLabError)
            raise exc_cls(rc, err or f"C API returned status code {rc}")
        raise RfLabError(
            RfLabStatus.ERR_INTERNAL,
            f"JSON output exceeded maximum buffer size ({self._MAX_BUF_BYTES} bytes).",
        )

    def version(self) -> str:
        raw = self._lib.rflab_version_string()
        return raw.decode("utf-8") if raw else ""

    def last_error(self) -> str:
        handle = self._handle
        if not handle:
            return ""
        buf = ctypes.create_string_buffer(4096)
        rc = int(self._lib.rflab_last_error(handle, buf, len(buf)))
        if rc != RfLabStatus.OK:
            return ""
        return buf.value.decode("utf-8", errors="replace")

    def start_virtual_bench(self, base_port: int = 0) -> None:
        if isinstance(base_port, bool) or not isinstance(base_port, int) or not (0 <= base_port <= 65535):
            raise RfLabInvalidArgumentError(
                RfLabStatus.ERR_INVALID_ARGUMENT,
                f"base_port must be an integer in [0, 65535], got {base_port!r}",
            )
        handle = self._require_handle()
        rc = int(self._lib.rflab_start_virtual_bench(handle, base_port))
        self._raise_for_status(rc)

    def stop_virtual_bench(self) -> None:
        handle = self._require_handle()
        rc = int(self._lib.rflab_stop_virtual_bench(handle))
        self._raise_for_status(rc)

    def discover_resources(self, extra_endpoints: list[str] | None = None) -> list[dict[str, Any]]:
        handle = self._require_handle()
        extra_bytes = (
            json.dumps(extra_endpoints).encode("utf-8")
            if extra_endpoints is not None
            else None
        )
        return self._call_json_out(
            lambda buf, cap: self._lib.rflab_discover_resources(handle, extra_bytes, buf, cap)
        )

    def list_profiles(self) -> list[dict[str, Any]]:
        handle = self._require_handle()
        return self._call_json_out(
            lambda buf, cap: self._lib.rflab_list_profiles(handle, buf, cap)
        )

    def load_plugin(self, dll_path: str | os.PathLike[str]) -> None:
        handle = self._require_handle()
        rc = int(self._lib.rflab_load_plugin(handle, str(dll_path).encode("utf-8")))
        self._raise_for_status(rc)

    def assign_role(
        self,
        role: RfLabRole | int,
        resource_addr: str,
        profile_id: str | None = "",
    ) -> None:
        role_int = _validate_role(role)
        handle = self._require_handle()
        pid_bytes = profile_id.encode("utf-8") if profile_id is not None else None
        rc = int(
            self._lib.rflab_assign_role(
                handle,
                role_int,
                resource_addr.encode("utf-8"),
                pid_bytes,
            )
        )
        self._raise_for_status(rc)

    def clear_role(self, role: RfLabRole | int) -> None:
        role_int = _validate_role(role)
        handle = self._require_handle()
        rc = int(self._lib.rflab_clear_role(handle, role_int))
        self._raise_for_status(rc)

    def scan_capabilities(self) -> dict[str, Any]:
        handle = self._require_handle()
        return self._call_json_out(
            lambda buf, cap: self._lib.rflab_scan_capabilities(handle, buf, cap)
        )

    def validate_chronograph(self, timing_plan: dict[str, Any]) -> dict[str, Any]:
        handle = self._require_handle()
        payload = json.dumps(timing_plan).encode("utf-8")
        return self._call_json_out(
            lambda buf, cap: self._lib.rflab_validate_chronograph(handle, payload, buf, cap)
        )

    def load_calibration_s2p(self, is_output_path: bool, s2p_path: str | os.PathLike[str]) -> None:
        handle = self._require_handle()
        rc = int(
            self._lib.rflab_load_calibration_s2p(
                handle,
                1 if is_output_path else 0,
                str(s2p_path).encode("utf-8"),
            )
        )
        self._raise_for_status(rc)

    def run_sweep(self, plan: dict[str, Any]) -> dict[str, Any]:
        handle = self._require_handle()
        payload = json.dumps(plan).encode("utf-8")
        return self._call_json_out(
            lambda buf, cap: self._lib.rflab_run_sweep_json(handle, payload, buf, cap)
        )

    def emergency_abort(self) -> None:
        handle = self._require_handle()
        rc = int(self._lib.rflab_emergency_abort(handle))
        self._raise_for_status(rc)


def _write_synthetic_s2p(path: Path, base_loss_db: float, slope_db_per_ghz: float) -> None:
    lines = ["! Synthetic RF Lab Python self-test calibration", "# Hz S RI R 50"]
    for i in range(41):
        freq_hz = 100.0e6 + (10.0e9 - 100.0e6) * (i / 40.0)
        loss_db = base_loss_db + slope_db_per_ghz * (freq_hz / 1.0e9)
        s21_mag = math.pow(10.0, -loss_db / 20.0)
        lines.append(f"{freq_hz:.6e} 0.0 0.0 {s21_mag:.9e} 0.0 {s21_mag:.9e} 0.0 0.0 0.0")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def _match_role_for_model(model: str) -> RfLabRole | None:
    m = model.upper()
    if "N5182B" in m:
        return RfLabRole.SOURCE
    if "U2044XA" in m:
        return RfLabRole.PIN_SENSOR
    if "NRP8S" in m:
        return RfLabRole.POUT_SENSOR
    if "2450" in m:
        return RfLabRole.BIAS_SUPPLY
    if "81150A" in m:
        return RfLabRole.PULSE_TIMING
    if "N5242B" in m:
        return RfLabRole.VNA
    if "FSW" in m:
        return RfLabRole.SPECTRUM_ANALYZER
    if "34980A" in m:
        return RfLabRole.SWITCH_MATRIX
    return None


def _self_test() -> int:
    repo_root = Path(__file__).resolve().parents[2]
    profiles_dir = repo_root / "profiles"

    with RfLabSession(profiles_dir=profiles_dir if profiles_dir.is_dir() else None) as lab:
        print(f"RF Lab C API version: {lab.version()}")
        profiles = lab.list_profiles()
        print(f"Loaded {len(profiles)} driver profile(s).")

        lab.start_virtual_bench(base_port=0)
        resources = lab.discover_resources()
        print(f"Discovered {len(resources)} instrument(s):")
        for res in resources:
            print(f"  {res['address']} -> {res['idn']}")
            role = _match_role_for_model(res.get("model", "") or res.get("idn", ""))
            if role is not None:
                lab.assign_role(role, res["address"], "")

        scan = lab.scan_capabilities()
        print("\nCapability Scan:")
        for entry in scan.get("measurements", []):
            reasons = "; ".join(entry.get("reasons", [])) or "Ready"
            print(f"  {entry['name']:<26} | {entry['status']:<16} | {reasons}")

        timing = lab.validate_chronograph(
            {
                "enabled": True,
                "period_s": 100.0e-6,
                "drain_delay_s": 0.0,
                "drain_width_s": 25.0e-6,
                "rf_delay_s": 5.0e-6,
                "rf_width_s": 15.0e-6,
                "sensor_gate_delay_s": 8.0e-6,
                "sensor_gate_width_s": 8.0e-6,
                "ref_clock_hz": 10.0e6,
                "use_external_trigger": True,
                "pulsed_drain": True,
            }
        )
        print(
            f"\nChronograph valid={timing['valid']}, "
            f"PRF={timing['prf_hz']:.1f} Hz, "
            f"duty={timing['duty_cycle_pct']:.2f}%"
        )

        with tempfile.TemporaryDirectory() as tmpdir:
            pin_s2p = Path(tmpdir) / "cal_pin.s2p"
            pout_s2p = Path(tmpdir) / "cal_pout.s2p"
            _write_synthetic_s2p(pin_s2p, base_loss_db=1.5, slope_db_per_ghz=0.35)
            _write_synthetic_s2p(pout_s2p, base_loss_db=20.0, slope_db_per_ghz=0.40)
            lab.load_calibration_s2p(False, pin_s2p)
            lab.load_calibration_s2p(True, pout_s2p)

        plan = {
            "name": "Python SDK CW Power Sweep",
            "safety": {
                "max_source_dbm": 19.0,
                "max_drain_current_a": 1.5,
                "max_gate_current_a": 0.05,
                "max_drain_voltage_v": 32.0,
                "enforce_pinch_off_sequence": True,
            },
            "steps": [
                {
                    "kind": "SetBias",
                    "name": "Safe GaN Bias Power-Up",
                    "bias_channels": [
                        {
                            "channel": 1,
                            "label": "Gate (Vgs)",
                            "target_voltage_v": -2.2,
                            "current_limit_a": 0.05,
                            "pinch_off_v": -4.0,
                            "ramp_step_v": 0.45,
                            "ramp_delay_s": 0.002,
                            "is_gate": True,
                        },
                        {
                            "channel": 2,
                            "label": "Drain (Vds)",
                            "target_voltage_v": 28.0,
                            "current_limit_a": 1.0,
                            "pinch_off_v": 0.0,
                            "ramp_step_v": 7.0,
                            "ramp_delay_s": 0.002,
                            "is_gate": False,
                        },
                    ],
                },
                {
                    "kind": "CwPowerSweep",
                    "name": "CW Power Sweep 2.4 GHz",
                    "start_freq_hz": 2.4e9,
                    "stop_freq_hz": 2.4e9,
                    "freq_points": 1,
                    "start_pin_dbm": -10.0,
                    "stop_pin_dbm": 15.0,
                    "power_points": 26,
                    "enable_power_leveling": True,
                    "level_tol_db": 0.1,
                },
            ],
        }

        result = lab.run_sweep(plan)
        pwr_results = result.get("power_results", [])
        if not pwr_results:
            print("ERROR: No power_results returned.")
            return 1

        cw = pwr_results[0]
        print("\nCW Power Sweep Summary:")
        print(f"  Small-Signal Gain : {cw['small_signal_gain_db']:.2f} dB")
        print(f"  P1dB (in / out)   : {cw['p1db_in_dbm']:.2f} dBm / {cw['p1db_out_dbm']:.2f} dBm")
        print(f"  Psat              : {cw['psat_dbm']:.2f} dBm")
        print(f"  Max PAE           : {cw['max_pae_pct']:.2f} %")
        lab.stop_virtual_bench()

    return 0


if __name__ == "__main__":
    raise SystemExit(_self_test())
