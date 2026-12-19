#!/usr/bin/env python3
r"""
Battlefield 1 VR Mod — Bidirectional Telemetry, Blackbox Capture & Hot-Tuner CLI.

Connects to:
  - Named Pipe:    \\.\pipe\BF1VR_Telemetry (JSON command/response RPC)
  - Shared Memory: Local\BF1VR_SharedState  (lock-free seqlock 90Hz snapshot)

Usage:
  python tools/bf1vr_probe.py --self-test
  python tools/bf1vr_probe.py status [--json]
  python tools/bf1vr_probe.py ring [count]
  python tools/bf1vr_probe.py bones
  python tools/bf1vr_probe.py 1p-dump
  python tools/bf1vr_probe.py capture [tag]
  python tools/bf1vr_probe.py set <key> <value>
  python tools/bf1vr_probe.py save
  python tools/bf1vr_probe.py action <name>
  python tools/bf1vr_probe.py shm
"""

from __future__ import annotations

import argparse
import ctypes
import json
import mmap
import sys
from typing import Any, Dict, List, Tuple

PIPE_NAME = r"\\.\pipe\BF1VR_Telemetry"
SHM_NAME = r"Local\BF1VR_SharedState"
SHM_MAGIC = 0x31464256  # 'VBF1'
SHM_VERSION = 2
SUPPORTED_HOST_EXES = ("bf1.exe", "bf1offline.exe")

KNOWN_ACTIONS = {
    "reload", "togglefiremode", "switchprimary", "switchsecondary",
    "gadget1", "gadget2", "grenade", "gasmask", "interact", "exitvehicle",
    "melee", "equipmelee", "spot", "crouch", "prone", "bigmap",
    "pause", "recenter", "jump", "toggledebughud", "fire",
}

KNOWN_CONFIG_KEYS = {
    "enablecomfortvignette", "comfortvignetteinnerradius", "comfortvignetteouterradius",
    "enabledynamic3dreticle", "immersivemode", "resolutionscale", "snapturndegrees",
    "autosprintstickthreshold", "physicalcrouchdropmeters",
    "foregripsnapradiusmeters", "foregripreleaseradiusmeters",
    "foregriphintradiusmeters", "hapticsstrength",
    "weaponaimpitchoffsetdeg", "weaponaimyawoffsetdeg", "weaponaimrolloffsetdeg",
    "weaponposoffsetright", "weaponposoffsetup", "weaponposoffsetforward",
    "hide1ptorsomesh", "enable1parmik", "showinhmddebugpanel",
    "onehandedweightdamping", "virtualgunstockstrength",
    "mountedweaponpitchoffsetdeg", "turretsticksensitivity",
    "chestgrenadepulldistancemeters", "tripodtwohandsmoothhz",
    "cinemafollowyawthresholddeg", "cinemafollowpitchthresholddeg",
}


class SharedTelemetryBlock(ctypes.Structure):
    _pack_ = 4
    _fields_ = [
        ("magic", ctypes.c_uint32),
        ("version", ctypes.c_uint32),
        ("seq", ctypes.c_uint32),
        ("structSize", ctypes.c_uint32),
        ("frameIndex", ctypes.c_uint64),
        ("timestampMs", ctypes.c_uint64),
        ("frameMs", ctypes.c_float),
        ("fps", ctypes.c_float),
        ("renderWidth", ctypes.c_uint32),
        ("renderHeight", ctypes.c_uint32),
        ("xrSessionState", ctypes.c_uint32),
        ("xrFocused", ctypes.c_uint32),
        ("activeViewMode", ctypes.c_uint32),
        ("cameraKind", ctypes.c_uint32),
        ("validSoldier", ctypes.c_uint32),
        ("validWeapon", ctypes.c_uint32),
        ("health", ctypes.c_float),
        ("maxHealth", ctypes.c_float),
        ("ammoInMag", ctypes.c_int32),
        ("ammoMagCapacity", ctypes.c_int32),
        ("ammoReserve", ctypes.c_int32),
        ("reticleHitDistance", ctypes.c_float),
        ("headWallFadeAlpha", ctypes.c_float),
        ("torsoHiddenActive", ctypes.c_uint32),
        ("armIkActive", ctypes.c_uint32),
        ("weaponBoneOverrideActive", ctypes.c_uint32),
        ("nativeBorderInputActive", ctypes.c_uint32),
        ("rayCasterActive", ctypes.c_uint32),
        ("isTwoHandedGripping", ctypes.c_uint32),
        ("liveButtonBits", ctypes.c_uint32),
        ("hmdPos", ctypes.c_float * 3),
        ("leftHandPos", ctypes.c_float * 3),
        ("rightHandPos", ctypes.c_float * 3),
        ("ringWriteCount", ctypes.c_uint32),
        ("captureCount", ctypes.c_uint32),
        ("leftProfile", ctypes.c_char * 64),
        ("rightProfile", ctypes.c_char * 64),
        ("lastAction", ctypes.c_char * 32),
    ]


def discover_bf1_host_processes() -> List[Dict[str, Any]]:
    """Enumerate running BF1 host processes (both bf1.exe and BF1OFFLINE.exe)."""
    if sys.platform != "win32":
        return []

    TH32CS_SNAPPROCESS = 0x00000002
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", ctypes.c_uint32),
            ("cntUsage", ctypes.c_uint32),
            ("th32ProcessID", ctypes.c_uint32),
            ("th32DefaultHeapID", ctypes.c_void_p),
            ("th32ModuleID", ctypes.c_uint32),
            ("cntThreads", ctypes.c_uint32),
            ("th32ParentProcessID", ctypes.c_uint32),
            ("pcPriClassBase", ctypes.c_long),
            ("dwFlags", ctypes.c_uint32),
            ("szExeFile", ctypes.c_wchar * 260),
        ]

    kernel32 = ctypes.windll.kernel32
    kernel32.CreateToolhelp32Snapshot.restype = ctypes.c_void_p
    kernel32.CreateToolhelp32Snapshot.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    kernel32.Process32FirstW.restype = ctypes.c_int
    kernel32.Process32FirstW.argtypes = [ctypes.c_void_p, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.restype = ctypes.c_int
    kernel32.Process32NextW.argtypes = [ctypes.c_void_p, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]

    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snap in (None, 0, INVALID_HANDLE_VALUE):
        return []

    found: List[Dict[str, Any]] = []
    try:
        pe = PROCESSENTRY32W()
        pe.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        if kernel32.Process32FirstW(snap, ctypes.byref(pe)):
            while True:
                exe_name = pe.szExeFile
                lower = exe_name.lower()
                if lower in SUPPORTED_HOST_EXES:
                    found.append({
                        "pid": int(pe.th32ProcessID),
                        "name": exe_name,
                        "mode": "offline_mp" if lower == "bf1offline.exe" else "campaign",
                    })
                if not kernel32.Process32NextW(snap, ctypes.byref(pe)):
                    break
    finally:
        kernel32.CloseHandle(snap)
    return found


def build_command_payload(cmd: str, **kwargs: Any) -> bytes:
    payload: Dict[str, Any] = {"cmd": cmd}
    payload.update(kwargs)
    return (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")


def parse_response_payload(raw: bytes) -> Dict[str, Any]:
    text = raw.decode("utf-8", errors="replace").strip()
    if not text:
        return {"ok": False, "error": "empty_response"}
    return json.loads(text)


def send_pipe_command(cmd: str, **kwargs: Any) -> Tuple[bool, Dict[str, Any]]:
    """Send a single-line JSON RPC request over \\\\.\\pipe\\BF1VR_Telemetry."""
    if sys.platform != "win32":
        return False, {"ok": False, "error": "windows_only"}

    kernel32 = ctypes.windll.kernel32
    GENERIC_READ = 0x80000000
    GENERIC_WRITE = 0x40000000
    OPEN_EXISTING = 3
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    kernel32.CreateFileW.restype = ctypes.c_void_p
    kernel32.CreateFileW.argtypes = [
        ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32,
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p,
    ]
    kernel32.WriteFile.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p,
    ]
    kernel32.ReadFile.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p,
    ]
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]

    h_pipe = kernel32.CreateFileW(
        PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, None, OPEN_EXISTING, 0, None
    )
    if h_pipe in (None, 0, INVALID_HANDLE_VALUE):
        err = ctypes.GetLastError()
        return False, {"ok": False, "error": "pipe_unavailable", "win32Error": err}

    try:
        req_bytes = build_command_payload(cmd, **kwargs)
        written = ctypes.c_uint32(0)
        if not kernel32.WriteFile(h_pipe, req_bytes, len(req_bytes), ctypes.byref(written), None):
            return False, {"ok": False, "error": "pipe_write_failed", "win32Error": ctypes.GetLastError()}

        chunks = []
        buf = ctypes.create_string_buffer(8192)
        while True:
            n_read = ctypes.c_uint32(0)
            ok = kernel32.ReadFile(h_pipe, buf, len(buf), ctypes.byref(n_read), None)
            if n_read.value > 0:
                chunks.append(buf.raw[: n_read.value])
                if b"\n" in buf.raw[: n_read.value]:
                    break
            if not ok or n_read.value == 0:
                break

        resp = parse_response_payload(b"".join(chunks))
        return bool(resp.get("ok", False)), resp
    finally:
        kernel32.CloseHandle(h_pipe)


def read_shared_memory() -> Tuple[bool, Dict[str, Any]]:
    """Read a consistent lock-free seqlock snapshot from Local\\BF1VR_SharedState."""
    size = ctypes.sizeof(SharedTelemetryBlock)
    try:
        mm = mmap.mmap(-1, size, tagname=SHM_NAME, access=mmap.ACCESS_READ)
    except OSError as exc:
        return False, {"ok": False, "error": "shm_unavailable", "detail": str(exc)}

    try:
        for _ in range(8):
            raw1 = mm[:size]
            blk = SharedTelemetryBlock.from_buffer_copy(raw1)
            if blk.magic != SHM_MAGIC or blk.version != SHM_VERSION:
                return False, {"ok": False, "error": "shm_magic_mismatch", "magic": hex(blk.magic)}
            if blk.seq & 1:
                continue
            raw2 = mm[:size]
            blk2 = SharedTelemetryBlock.from_buffer_copy(raw2)
            if blk.seq == blk2.seq:
                return True, {
                    "ok": True,
                    "seq": blk.seq,
                    "frameIndex": blk.frameIndex,
                    "fps": round(blk.fps, 2),
                    "frameMs": round(blk.frameMs, 2),
                    "resolution": f"{blk.renderWidth}x{blk.renderHeight}",
                    "xrSessionState": blk.xrSessionState,
                    "xrFocused": bool(blk.xrFocused),
                    "viewMode": "DirectHMD" if blk.activeViewMode == 1 else "Cinema",
                    "cameraKind": blk.cameraKind,
                    "validSoldier": bool(blk.validSoldier),
                    "validWeapon": bool(blk.validWeapon),
                    "health": round(blk.health, 1),
                    "maxHealth": round(blk.maxHealth, 1),
                    "ammoInMag": blk.ammoInMag,
                    "ammoReserve": blk.ammoReserve,
                    "torsoHiddenActive": bool(blk.torsoHiddenActive),
                    "armIkActive": bool(blk.armIkActive),
                    "weaponBoneOverrideActive": bool(blk.weaponBoneOverrideActive),
                    "nativeBorderInputActive": bool(blk.nativeBorderInputActive),
                    "rayCasterActive": bool(blk.rayCasterActive),
                    "leftProfile": blk.leftProfile.decode("utf-8", errors="replace"),
                    "rightProfile": blk.rightProfile.decode("utf-8", errors="replace"),
                    "lastAction": blk.lastAction.decode("utf-8", errors="replace"),
                }
        return False, {"ok": False, "error": "shm_seqlock_contention"}
    finally:
        mm.close()


def format_status_report(data: Dict[str, Any]) -> str:
    perf = data.get("perf", {})
    xr = data.get("xr", {})
    cam = data.get("camera", {})
    sol = data.get("soldier", {})
    weap = data.get("weapon", {})
    sub = data.get("subsystems", {})
    inp = data.get("input", {})

    def flag(v: Any) -> str:
        return "ON " if v else "OFF"

    lines = [
        "=== BF1VR Live Telemetry Status ===",
        f"Frame #{data.get('frameIndex', 0)} | {perf.get('fps', 0):.1f} FPS ({perf.get('frameMs', 0):.2f} ms) | {perf.get('width', 0)}x{perf.get('height', 0)}",
        f"OpenXR : running={xr.get('running')} state={xr.get('sessionState')} focused={xr.get('focused')} mode={xr.get('viewMode')}",
        f"Profile: L={xr.get('leftProfile') or 'none'} | R={xr.get('rightProfile') or 'none'}",
        f"Camera : {cam.get('kind')} | eyeH={cam.get('localEyeHeight', 0):.2f}m | vanillaHudHidden={cam.get('vanillaHudHidden')}",
        f"Soldier: valid={sol.get('valid')} alive={sol.get('alive')} HP={sol.get('health', 0):.0f}/{sol.get('maxHealth', 0):.0f} wallFade={sol.get('headWallFadeAlpha', 0):.2f}",
        f"Weapon : valid={weap.get('valid')} ammo={weap.get('ammoInMag', 0)}/{weap.get('ammoReserve', 0)} 1H={weap.get('isOneHanded')} reticle={weap.get('reticleHitDistance', 0):.1f}m blocked={weap.get('barrelBlocked')}",
        f"Input  : mode={inp.get('mode')} 2H={inp.get('twoHanded')} hintRing={inp.get('foregripHintRing')} crouch={inp.get('physicalCrouch')} lastAction={inp.get('lastAction') or '---'}",
        "--- Subsystem Checklist ---",
        f"  [{flag(sub.get('torsoHiddenActive'))}] 1P Torso/Collar Hidden",
        f"  [{flag(sub.get('armIkActive'))}] 2-Bone Analytical Arm IK (alpha={sub.get('ikCrossfadeAlpha', 0):.2f})",
        f"  [{flag(sub.get('weaponBoneOverrideActive'))}] 6DoF 1P Weapon Bone Override (skelTicks={sub.get('skeletonHookTicks', 0)}, swcTicks={sub.get('swcHookTicks', 0)})",
        f"  [{flag(sub.get('nativeBorderInputActive'))}] Native BorderInputNode Injection (ticks={sub.get('nativeInputTicks', 0)}, pulses={sub.get('nativePulseCount', 0)})",
        f"  [{flag(sub.get('rayCasterActive'))}] IPhysicsRayCaster::vtable[1]",
    ]
    return "\n".join(lines)


def run_self_test() -> int:
    """Offline protocol, struct layout, command serializer, and graceful-disconnect self-test."""
    # 1. Verify command serialization round-trips
    for cmd, kw in [
        ("status", {}),
        ("ring", {"count": 120}),
        ("bones", {}),
        ("1p-dump", {}),
        ("capture", {"tag": "selftest"}),
        ("set", {"key": "weaponAimPitchOffsetDeg", "value": "12.5"}),
        ("set", {"key": "oneHandedWeightDamping", "value": "1.2"}),
        ("set", {"key": "virtualGunstockStrength", "value": "0.8"}),
        ("set", {"key": "mountedWeaponPitchOffsetDeg", "value": "-25.0"}),
        ("set", {"key": "turretStickSensitivity", "value": "1.2"}),
        ("set", {"key": "chestGrenadePullDistanceMeters", "value": "0.24"}),
        ("set", {"key": "tripodTwoHandSmoothHz", "value": "9.0"}),
        ("set", {"key": "cinemaFollowYawThresholdDeg", "value": "30.0"}),
        ("set", {"key": "cinemaFollowPitchThresholdDeg", "value": "20.0"}),
        ("save", {}),
        ("action", {"name": "Reload"}),
    ]:
        raw = build_command_payload(cmd, **kw)
        assert raw.endswith(b"\n"), f"Command {cmd} missing newline framing"
        parsed = parse_response_payload(raw)
        assert parsed["cmd"] == cmd, f"Command roundtrip mismatch for {cmd}"

    # 2. Verify SharedTelemetryBlock layout and pack alignment
    blk = SharedTelemetryBlock()
    blk.magic = SHM_MAGIC
    blk.version = SHM_VERSION
    blk.structSize = ctypes.sizeof(SharedTelemetryBlock)
    blk.frameIndex = 12345
    blk.fps = 89.5
    blk.leftProfile = b"/interaction_profiles/bytedance/pico4_controller"
    raw_bytes = bytes(blk)
    blk2 = SharedTelemetryBlock.from_buffer_copy(raw_bytes)
    assert blk2.magic == SHM_MAGIC
    assert blk2.version == SHM_VERSION
    assert blk2.structSize == ctypes.sizeof(SharedTelemetryBlock)
    assert blk2.frameIndex == 12345
    assert abs(blk2.fps - 89.5) < 1e-4
    assert blk2.leftProfile == b"/interaction_profiles/bytedance/pico4_controller"

    # 3. Verify status formatter handles full mock payload cleanly
    mock_status = {
        "ok": True,
        "frameIndex": 900,
        "perf": {"fps": 89.4, "frameMs": 11.18, "width": 2024, "height": 2024},
        "xr": {"running": True, "sessionState": 5, "focused": True, "viewMode": "DirectHMD",
               "leftProfile": "/interaction_profiles/bytedance/pico4_controller",
               "rightProfile": "/interaction_profiles/bytedance/pico4_controller"},
        "camera": {"kind": "InfantryFirstPerson", "localEyeHeight": 1.56, "vanillaHudHidden": True},
        "soldier": {"valid": True, "alive": True, "health": 100.0, "maxHealth": 100.0, "headWallFadeAlpha": 0.0},
        "weapon": {"valid": True, "ammoInMag": 20, "ammoReserve": 80, "isOneHanded": False,
                   "reticleHitDistance": 24.5, "barrelBlocked": False},
        "subsystems": {"torsoHiddenActive": True, "armIkActive": True, "weaponBoneOverrideActive": True,
                       "nativeBorderInputActive": True, "rayCasterActive": True, "ikCrossfadeAlpha": 1.0,
                       "nativeInputTicks": 400, "nativePulseCount": 3, "skeletonHookTicks": 400, "swcHookTicks": 400},
        "input": {"mode": "NATIVE", "twoHanded": True, "foregripHintRing": False,
                  "physicalCrouch": False, "lastAction": "Reload"},
    }
    report = format_status_report(mock_status)
    assert "Native BorderInputNode Injection" in report
    assert "2-Bone Analytical Arm IK" in report

    # 4. Verify offline/disconnected pipe call degrades gracefully without raising
    ok, resp = send_pipe_command("status")
    assert isinstance(resp, dict) and "ok" in resp

    # 5. Verify dual-host process discovery (bf1.exe + BF1OFFLINE.exe) runs cleanly
    hosts = discover_bf1_host_processes()
    assert isinstance(hosts, list)
    assert "bf1.exe" in SUPPORTED_HOST_EXES and "bf1offline.exe" in SUPPORTED_HOST_EXES

    print(f"[PASS] bf1vr_probe offline self-test passed (SharedTelemetryBlock={ctypes.sizeof(SharedTelemetryBlock)}B, "
          f"actions={len(KNOWN_ACTIONS)}, configKeys={len(KNOWN_CONFIG_KEYS)}, liveConnected={ok}, hosts={len(hosts)}).")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="BF1VR Telemetry, Blackbox Capture & Hot-Tuner CLI")
    parser.add_argument("--self-test", action="store_true", help="Run offline protocol & struct self-test")
    sub = parser.add_subparsers(dest="subcmd")

    p_status = sub.add_parser("status", help="Query full live VR status & subsystem checklist")
    p_status.add_argument("--json", action="store_true", help="Print raw JSON")

    p_ring = sub.add_parser("ring", help="Dump recent frames from the 5-second (450-frame) ring buffer")
    p_ring.add_argument("count", nargs="?", type=int, default=60)

    sub.add_parser("bones", help="Dump live 1P skeleton & weapon bone positions")
    sub.add_parser("1p-dump", help="Dump deep 1P Ant1/BodyComp/ActiveWeapon skeleton & skinning diagnostics")

    p_cap = sub.add_parser("capture", help="Save left_eye.png, right_eye.png & snapshot.json blackbox bundle")
    p_cap.add_argument("tag", nargs="?", default="manual")

    p_set = sub.add_parser("set", help="Live hot-tune a VRConfig key without restarting BF1")
    p_set.add_argument("key")
    p_set.add_argument("value")

    sub.add_parser("save", help="Persist live VRConfig changes to bf1vr.ini")

    p_act = sub.add_parser("action", help="Trigger a remote gameplay/debug action")
    p_act.add_argument("name")

    sub.add_parser("shm", help="Read lock-free Local\\BF1VR_SharedState directly")
    sub.add_parser("hosts", help="List running BF1 host processes (bf1.exe / BF1OFFLINE.exe)")

    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.subcmd:
        parser.print_help()
        return 1

    if args.subcmd == "hosts":
        print(json.dumps({"ok": True, "hosts": discover_bf1_host_processes()}, indent=2))
        return 0

    if args.subcmd == "shm":
        ok, data = read_shared_memory()
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "status":
        ok, data = send_pipe_command("status")
        if ok and not args.json:
            print(format_status_report(data))
        else:
            print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "ring":
        ok, data = send_pipe_command("ring", count=args.count)
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "bones":
        ok, data = send_pipe_command("bones")
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "1p-dump":
        ok, data = send_pipe_command("1p-dump")
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "capture":
        ok, data = send_pipe_command("capture", tag=args.tag)
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "set":
        ok, data = send_pipe_command("set", key=args.key, value=args.value)
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "save":
        ok, data = send_pipe_command("save")
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    if args.subcmd == "action":
        ok, data = send_pipe_command("action", name=args.name)
        print(json.dumps(data, indent=2))
        return 0 if ok else 2

    return 1


if __name__ == "__main__":
    sys.exit(main())
