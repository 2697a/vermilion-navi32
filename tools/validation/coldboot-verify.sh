#!/bin/bash
# SPDX-License-Identifier: MIT
# coldboot-verify.sh: read-only post-boot verification of the promoted L1 stack
# (NVMTL_SURFACE_GPU_IN=1 in the router conf, receipts, plugin load).
# Run after the desktop is up on the new boot; no sudo needed. Changes nothing.
#
#   bash tools/validation/coldboot-verify.sh
#
# One PASS/FAIL/WARN line per check; exit 1 if any FAIL. WARN never fails the run.
# Expects mid-boot allow-list "held" state (METAL_LIST_HELD): the gate restores the
# metaltest baseline at boot start, verifies, then keeps WindowServer permitted for
# the rest of the boot (see .agents/findings/2026-12-12-iosurface-alias-probe.md).
set -u
export PATH=/usr/bin:/bin:/usr/sbin:/sbin

BASE='/Library/Application Support/Vermilion7700XT-PhxBoot'
STAGE='/Library/Application Support/Vermilion7700XT-Test'
GPU='/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU'
BUNDLE="$GPU/NVMTLDriver.bundle"
EXPECT_SHA=51d6d297dd5c389e682a8680d881e85e34ff6cd26b0315d32cf7bff84c7d21a4
EXPECT_CONF=$(printf 'NVMTL_WS_PRESENT_CDCOPY=1\nNVMTL_SURFACE_HOST_PLANES=1\nNVMTL_PLANEHOST_SHARE=1\nNVMTL_SURFACE_GPU_IN=1')

boot_epoch=$(sysctl -n kern.boottime | awk '{gsub(/,/,"",$4); print $4}')
bid=$(sysctl -n kern.bootsessionuuid)
fails=0
warns=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; fails=$((fails+1)); }
warn() { echo "WARN  $*"; warns=$((warns+1)); }
info() { echo "INFO  $*"; }
newer_than_boot() { [[ $(stat -f %m "$1" 2>/dev/null || echo 0) -ge $((boot_epoch - 5)) ]]; }

ref=$(mktemp /tmp/coldboot-ref.XXXXXX)
trap 'rm -f "$ref"' EXIT
touch -t "$(date -r $((boot_epoch - 5)) '+%Y%m%d%H%M.%S')" "$ref"

echo "== coldboot-verify $(date '+%F %T')"
echo "boot $bid at $(date -r "$boot_epoch" '+%F %T'); macOS $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
[[ $(sw_vers -buildVersion) == 25G342 ]] && pass 'OS build 25G342 (gate requirement)' ||
    fail "OS build $(sw_vers -buildVersion) != 25G342 (gate refuses)"

# --- 1) gate boot report
LOG="$BASE/run-$bid.log"
if [[ -f "$LOG" ]]; then
    newer_than_boot "$LOG" && pass "gate log run-$bid.log written this boot" || warn 'gate log predates this boot'
    grep -q "MEDIA_GATE_STARTED.*boot=$bid" "$LOG" && pass 'MEDIA_GATE_STARTED for this boot' ||
        fail 'gate log has no MEDIA_GATE_STARTED line for this boot'
    grep -q 'GPU_RUNTIME_READY' "$LOG" && pass 'GPU_RUNTIME_READY (receipts verified at boot start)' ||
        fail 'GPU_RUNTIME_READY missing (gate receipt preflight failed)'
    grep -q 'NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver: OK' "$LOG" &&
        pass 'installed.sha256 plugin line OK at boot' || fail 'plugin receipt line failed at boot'
    grep -q 'PRESENT_OBSERVED' "$LOG" && pass 'PRESENT_OBSERVED (WS presents counted)' || fail 'PRESENT_OBSERVED missing'
    grep -q 'DISPLAY_PATH_READY' "$LOG" && pass 'DISPLAY_PATH_READY' || fail 'DISPLAY_PATH_READY missing'
    endline=$(grep '^END ' "$LOG" | tail -1)
    [[ $endline == 'END 0 '* ]] && pass "gate finished: $endline" || fail "gate did not finish clean: ${endline:-no END line}"
else
    fail "no gate boot log $LOG"
fi

# --- 2) router conf
C="$GPU/nvmtl/nvrm610.conf"
if [[ -f "$C" ]]; then
    [[ $(cat "$C") == "$EXPECT_CONF" ]] && pass 'conf has the 4 promoted knobs' ||
        fail "conf mismatch: $(tr '\n' ' ' < "$C")"
    newer_than_boot "$C" && pass "conf rewritten this boot ($(stat -f '%Sm' "$C"))" ||
        fail 'conf not rewritten this boot (router prepare/fallback did not run?)'
    [[ $(stat -f '%u:%g:%Lp' "$C") == 0:0:644 ]] && pass 'conf perms 0:0:644' || warn "conf perms $(stat -f '%u:%g:%Lp' "$C")"
else
    fail 'conf missing'
fi

# --- 3) receipts / artifacts (structural; verify_gpu_runtime itself is not run here
#        because it demands the baseline list, which is held mid-boot by design)
[[ $(shasum -a 256 "$BUNDLE/Contents/MacOS/NVMTLDriver" | cut -d' ' -f1) == "$EXPECT_SHA" ]] &&
    pass "live plugin = $EXPECT_SHA" || fail 'live plugin hash mismatch'
[[ $(shasum -a 256 "$STAGE/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver" | cut -d' ' -f1) == "$EXPECT_SHA" ]] &&
    pass 'stage mirror plugin hash matches' || fail 'stage mirror plugin hash mismatch'
grep -qF "$EXPECT_SHA  NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver" "$BASE/installed.sha256" &&
    pass 'installed.sha256 plugin line' || fail 'installed.sha256 plugin line mismatch'
(cd "$BUNDLE" && find . -type f -exec shasum -a 256 {} + | LC_ALL=C sort) | cmp -s - "$STAGE/.nvmtl-runtime.sha256" &&
    pass 'runtime receipt matches live bundle' || fail 'runtime receipt does not match live bundle'
cmp -s "$STAGE/bin/libvulkan_radeon.dylib" "$GPU/nvmtl/libvulkan_radeon.dylib" &&
    pass 'stage RADV == live RADV' || fail 'stage RADV != live RADV'
codesign --verify --strict "$BUNDLE" >/dev/null 2>&1 && pass 'live bundle signature (strict)' || fail 'live bundle signature'
[[ $(stat -f '%u:%g:%Lp' "$BUNDLE/Contents/MacOS/NVMTLDriver") == 0:0:755 ]] &&
    pass 'plugin perms 0:0:755' || fail "plugin perms $(stat -f '%u:%g:%Lp' "$BUNDLE/Contents/MacOS/NVMTLDriver")"
[[ $(stat -f '%u:%g:%Lp' "$BUNDLE/Contents/MacOS/air-runtime/libLLVM.dylib") == 0:0:755 ]] &&
    pass 'libLLVM perms 0:0:755' || fail 'libLLVM perms'
[[ $(stat -f '%u:%g:%Lp' "$STAGE/.nvmtl-runtime.sha256") == 0:0:644 ]] &&
    pass 'runtime receipt perms 0:0:644' || fail 'runtime receipt perms'

# --- 4) allow list: mid-boot "held" is the designed state (METAL_LIST_HELD).
L="$STAGE/metaltest-allow.list"
if [[ -f "$L" ]]; then
    sz=$(stat -f %z "$L"); md=$(stat -f '%u:%g:%Lp' "$L")
    case $sz in
        23) pass "allow list held, WindowServer permitted (23B $md)" ;;
        10) if [[ -e "$L.before-phx7700" ]]; then
                warn 'allow list at baseline with backup present (unexpected mid-boot)'
            else
                warn 'allow list at baseline, no backup: a WS restart this boot can crash (metaltest-allow-handoff)'
            fi ;;
        *) warn "allow list unexpected size $sz ($md)" ;;
    esac
    if [[ -f "$LOG" ]] && grep -q 'METAL_LIST_HELD' "$LOG"; then
        [[ $sz == 23 ]] && pass 'boot log METAL_LIST_HELD consistent with held list' ||
            warn 'boot log says METAL_LIST_HELD but list is not held'
    fi
    [[ -e "$L.before-phx7700" ]] && pass 'baseline backup .before-phx7700 present (next boot restores)' ||
        { [[ $sz == 23 ]] && fail 'held list without baseline backup (next boot cannot restore)'; }
else
    fail 'allow list missing'
fi

# --- 5) L0 gpupresent arming
G="$BASE/gpupresent-status.log"
if [[ -f "$G" ]] && newer_than_boot "$G"; then
    last_prepared=$(grep 'PREPARED' "$G" | tail -1)
    [[ $last_prepared == *'surfplanes_conf=1'* ]] && pass "gpupresent PREPARED with surfplanes_conf=1" ||
        warn "gpupresent PREPARED without surfplanes_conf=1: $last_prepared"
    grep -q "ARMED boot=$bid" "$G" && pass 'gpupresent ARMED for this boot' || warn 'gpupresent ARMED line for this boot missing'
else
    warn 'gpupresent-status.log missing or not updated this boot'
fi

# --- 6) WindowServer + plugin evidence (nvmtl log is per-process, wiped at boot)
ws=$(pgrep -x WindowServer | head -1)
[[ -n "$ws" ]] && pass "WindowServer pid $ws" || fail 'WindowServer not running'
NV=/tmp/nvmtl.log
if [[ -f "$NV" ]] && newer_than_boot "$NV"; then
    grep -q "^pid ${ws} NVMTL: conf: 4 knob" "$NV" && pass "plugin loaded in WS $ws with 4 knobs" ||
        warn "no 'conf: 4 knob(s) read' line for pid $ws yet"
    grep -qE "^pid ${ws} NVMTL:[[:space:]]+allow-listed: WindowServer$" "$NV" && pass 'plugin allow-listed WindowServer' ||
        warn 'no allow-listed line for WS yet'
    info "B-02 out-of-pass plane-in copies so far: $(grep -c "^pid ${ws} NVMTL: B-02 plane-in" "$NV")"
    info "G13 surface-in lines so far: $(grep -c "^pid ${ws} NVMTL: G13 surface-in" "$NV")"
    grep "^pid ${ws} NVMTL: ws gpu present:" "$NV" | tail -2 | sed 's/^/INFO  /'
else
    warn '/tmp/nvmtl.log missing or stale (plugin not loaded / not logging yet)'
fi

# --- 7) WindowServer crash or spin reports since boot
crashes=$(find /Library/Logs/DiagnosticReports "$HOME/Library/Logs/DiagnosticReports" \
    -maxdepth 1 -name 'WindowServer*' -newer "$ref" 2>/dev/null)
[[ -z "$crashes" ]] && pass 'no WindowServer crash/spin reports since boot' ||
    fail "WindowServer reports since boot: $(echo "$crashes" | tr '\n' ' ')"

echo "== result: $fails FAIL, $warns WARN"
[[ $fails -eq 0 ]] && echo 'ALL GOOD' || echo 'ATTENTION NEEDED'
exit $((fails > 0))
