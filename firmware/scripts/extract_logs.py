#!/usr/bin/env python3
"""
Unified UEFI + Windows OS-Log + Hardware Register + Thermal + Framebuffer
Log Extractor for Samsung Galaxy Tab S 10.5 LTE (SM-T805Y / Exynos 5420).

Usage (from WSL2 with 1209:0001 attached):
  python3 extract_logs.py [--out DIR] [--no-screen]
"""
import argparse
import datetime
import os
import re
import struct
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
USBDBG = os.path.join(SCRIPT_DIR, "usbdbg.py")
FB2PNG = os.path.join(SCRIPT_DIR, "fb2png.py")
DEFAULT_LOG_ROOT = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "logs"))

HW_REGS = [
    ("PMU_INFORM2",       0x10040808),
    ("PMU_INFORM3",       0x1004080C),
    ("PMU_PS_HOLD",       0x1004330C),
    ("PMU_CORE0_STATUS",  0x10042004),
    ("PMU_CORE1_STATUS",  0x10042084),
    ("PMU_CORE2_STATUS",  0x10042104),
    ("PMU_CORE3_STATUS",  0x10042184),
    ("SYSRAM_BOOT_VEC",   0x0207301C),
    ("SYSRAM_CPU0_STATE", 0x02073028),
    ("SYSRAM_CPU1_STATE", 0x0207302C),
    ("SYSRAM_CPU2_STATE", 0x02073030),
    ("SYSRAM_CPU3_STATE", 0x02073034),
    ("MCT_G_CNT_L",       0x101C0100),
    ("MCT_G_CNT_U",       0x101C0104),
    ("MCT_G_TCON",        0x101C0240),
    ("MCT_G_INT_CSTAT",   0x101C0244),
    ("MCT_G_INT_ENB",     0x101C0248),
    ("GICD_TYPER",        0x10481004),
    ("GICD_ITARGETSR0",   0x10481800),
    ("COMBINER_G23_EN",   0x10440050),
    ("FIMD1_VIDCON0",     0x14400000),
    ("FIMD1_TRIGCON",     0x144201A4),
    ("PARK_MB1_PROCID",   0x9E082000),
    ("PARK_MB1_JUMP",     0x9E082008),
    ("PARK_MB1_STATE",    0x9E082800),
    ("PARK_MB1_JMPSEEN",  0x9E082818),
    ("PARK_MB2_STATE",    0x9E083800),
    ("PARK_MB3_STATE",    0x9E084800),
]

TMU_REGS = [
    ("TMU0_TRIMINFO",     0x10060000),
    ("TMU0_CUR_TEMP",     0x10060040),
    ("TMU1_TRIMINFO",     0x10064000),
    ("TMU1_CUR_TEMP",     0x10064040),
    ("TMU2_TRIMINFO",     0x10068000),
    ("TMU2_CUR_TEMP",     0x10068040),
    ("TMU3_TRIMINFO",     0x1006C000),
    ("TMU3_CUR_TEMP",     0x1006C040),
    ("TMU4_TRIMINFO",     0x100A0000),
    ("TMU4_CUR_TEMP",     0x100A0040),
]


def run_usbdbg(*args, timeout=30):
    cmd = ["python3", USBDBG, *args]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def peek32(addr):
    r = run_usbdbg("peek", f"0x{addr:08x}", timeout=10)
    txt = r.stdout.strip()
    m = re.search(r":[ \t]+(?:0x)?([0-9a-fA-F]{8})\b", txt)
    if m:
        return int(m.group(1), 16)
    m2 = re.findall(r"(?:0x)?([0-9a-fA-F]{8})\b", txt)
    if len(m2) >= 2:
        return int(m2[-1], 16)
    return None


def decode_tmu_c(cur_val, trim_val):
    if cur_val is None or trim_val is None:
        return None
    code = cur_val & 0xFF
    if code < 31 or code > 146:
        return None
    trim = trim_val & 0xFF
    if trim < 16 or trim > 76 or ((trim_val >> 8) & 0xFF) != 0:
        trim = 55
    return code - trim + 25


def extract_uefi_ring(raw_bytes):
    # EXYNOS_LOG_RING header (ExynosLogRing.h): Magic, WriteIdx, ReadIdx, FbFlags, FbCursor, ...
    if len(raw_bytes) < 64:
        return "", "ring too short"
    magic, write_idx, read_idx = struct.unpack_from("<4sII", raw_bytes, 0)
    # Find printable data start (header is 16 or 24 or 32 bytes; scan for first ASCII line)
    if magic in (b"LOGR", b"RGOL", b"EXLG"):
        # ExynosLogRing.h header size check: Data starts at offset 20 or 24 or 32
        hdr_off = 24
        for cand in (20, 24, 32, 16):
            sample = raw_bytes[cand:cand + 32]
            if all(32 <= b < 127 or b in (9, 10, 13) for b in sample[:16]) and any(b >= 65 for b in sample[:16]):
                hdr_off = cand
                break
        data_len = len(raw_bytes) - hdr_off
        if 0 < write_idx <= data_len:
            text = raw_bytes[hdr_off:hdr_off + write_idx].decode("utf-8", errors="replace")
        else:
            pos = write_idx % data_len if data_len else 0
            text = (raw_bytes[hdr_off + pos:] + raw_bytes[hdr_off:hdr_off + pos]).decode("utf-8", errors="replace")
        return text, f"magic={magic!r} write={write_idx} read={read_idx} hdr_off={hdr_off}"
    # Fallback: extract printable ASCII run
    text = raw_bytes.decode("utf-8", errors="ignore")
    return text, f"unknown_magic={magic!r}"


def extract_oslog(raw_bytes):
    if len(raw_bytes) < 16:
        return "", "too short"
    magic, head, r0, r1 = struct.unpack_from("<4sIII", raw_bytes, 0)
    info = f"magic={magic!r} head={head} r0=0x{r0:x} r1=0x{r1:x}"
    if magic != b"OSLG":
        return "", info + " (no valid OSLG header - cold boot or cleared)"
    n = min(head, len(raw_bytes) - 16)
    text = raw_bytes[16:16 + n].decode("utf-8", errors="replace")
    return text, info


def main():
    ap = argparse.ArgumentParser(description="Extract SM-T805Y UEFI/Windows diagnostic logs over USB.")
    ap.add_argument("--out", default=None, help="Output bundle directory")
    ap.add_argument("--no-screen", action="store_true", help="Skip 16 MB framebuffer PNG capture")
    ap.add_argument("--tmu", action="store_true", help="Also peek Exynos TMU0..4 registers (requires TMU clocks ungated)")
    args = ap.parse_args()

    ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out_dir = args.out or os.path.join(DEFAULT_LOG_ROOT, f"bundle-{ts}")
    os.makedirs(out_dir, exist_ok=True)

    summary = []
    summary.append(f"=== SM-T805Y Diagnostic Log Bundle ({ts}) ===")

    # 1. Ping
    r = run_usbdbg("ping", timeout=10)
    if "PONG" not in r.stdout:
        print(f"ERROR: UEFI USB debug channel (1209:0001) did not respond: {r.stdout} {r.stderr}", file=sys.stderr)
        return 1
    summary.append("USB Diag: PING -> PONG")

    # 2. Volumes
    vols = run_usbdbg("volumes", timeout=15).stdout.strip()
    with open(os.path.join(out_dir, "volumes.txt"), "w", encoding="utf-8") as f:
        f.write(vols + "\n")
    summary.append(f"Volumes:\n{vols}")

    # 3. Persistent Windows OS Log Ring (0x9E000000, 64 KiB)
    oslog_bin = os.path.join(out_dir, "oslog.bin")
    run_usbdbg("dump", "0x9E000000", "0x10000", oslog_bin, timeout=45)
    os_text, os_info = extract_oslog(open(oslog_bin, "rb").read()) if os.path.exists(oslog_bin) else ("", "dump failed")
    with open(os.path.join(out_dir, "oslog.txt"), "w", encoding="utf-8") as f:
        f.write(f"# {os_info}\n{os_text}\n")
    summary.append(f"\n[OS_LOG @ 0x9E000000] {os_info}")
    if os_text.strip():
        summary.append(os_text.strip())

    # 4. UEFI Boot Log Ring (0x40F00000, 256 KiB -> full PrePi + DXE log)
    ring_bin = os.path.join(out_dir, "uefi-ring.bin")
    run_usbdbg("dump", "0x40F00000", "0x40000", ring_bin, timeout=60)
    uefi_text, uefi_info = extract_uefi_ring(open(ring_bin, "rb").read()) if os.path.exists(ring_bin) else ("", "dump failed")
    with open(os.path.join(out_dir, "uefi-boot.log"), "w", encoding="utf-8") as f:
        f.write(uefi_text)
    lines = uefi_text.splitlines()
    errs = [ln for ln in lines if any(k in ln for k in ("ERROR", "Error", "FAIL", "ASSERT", "MpPark", "SimpleFb", "TouchDxe", "DwMmc"))]
    summary.append(f"\n[UEFI LOG_RING @ 0x40F00000] {uefi_info} ({len(lines)} lines)")
    if errs:
        summary.append("Key UEFI lines:")
        summary.extend("  " + ln for ln in errs[-25:])

    # 5. Hardware & Thermal Register Snapshot
    regs = {}
    hw_lines = []
    reg_list = list(HW_REGS) + (list(TMU_REGS) if args.tmu else [])
    for name, addr in reg_list:
        val = peek32(addr)
        regs[name] = val
        hw_lines.append(f"{name:20s} @ 0x{addr:08x} = {f'0x{val:08x}' if val is not None else 'ERR'}")

    temp_str = "skipped (pass --tmu)"
    if args.tmu:
        temps = {
            "CPU0": decode_tmu_c(regs.get("TMU0_CUR_TEMP"), regs.get("TMU0_TRIMINFO")),
            "CPU1": decode_tmu_c(regs.get("TMU1_CUR_TEMP"), regs.get("TMU1_TRIMINFO")),
            "CPU2": decode_tmu_c(regs.get("TMU2_CUR_TEMP"), regs.get("TMU3_TRIMINFO")),
            "CPU3": decode_tmu_c(regs.get("TMU3_CUR_TEMP"), regs.get("TMU4_TRIMINFO")),
            "GPU":  decode_tmu_c(regs.get("TMU4_CUR_TEMP"), regs.get("TMU2_TRIMINFO")),
        }
        temp_str = ", ".join(f"{k}={v}C" if v is not None else f"{k}=N/A" for k, v in temps.items())
    hw_lines.append("")
    hw_lines.append(f"TMU Temperatures: {temp_str}")
    with open(os.path.join(out_dir, "hw-snapshot.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(hw_lines) + "\n")
    summary.append(f"\n[HW / Thermal Snapshot]\n  TMU: {temp_str}")
    core_parts = []
    for i in range(4):
        v = regs.get(f"PMU_CORE{i}_STATUS")
        core_parts.append(f"C{i}=0x{v:x}" if v is not None else f"C{i}=ERR")
    summary.append("  PMU Cores: " + ", ".join(core_parts))

    # 6. Optional Framebuffer Screenshot
    if not args.no_screen and os.path.exists(FB2PNG):
        fb_raw = os.path.join(out_dir, "fb.raw")
        fb_png = os.path.join(out_dir, "screen.png")
        r_fb = run_usbdbg("dump", "0x67000000", "0xFA0000", fb_raw, timeout=90)
        if r_fb.returncode == 0 and os.path.exists(fb_raw):
            subprocess.run(["python3", FB2PNG, fb_raw, fb_png], capture_output=True)
            os.remove(fb_raw)
            summary.append(f"\n[Framebuffer] Saved screenshot -> {fb_png}")

    summary_txt = "\n".join(summary) + "\n"
    with open(os.path.join(out_dir, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(summary_txt)

    print(summary_txt)
    print(f"Bundle saved to: {out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
