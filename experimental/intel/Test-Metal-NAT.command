#!/bin/bash
# Double-click on a Mac desktop. Only the diskless tests run here.
set -euo pipefail
cd "$(dirname "$0")"
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
export PYTHONDONTWRITEBYTECODE=1
unset PT_TARGET PT_NEW_DISK_GIB PT_GL_OVERLAY PT_OVERLAY_TEST PT_OVERLAY_METAL_TEST
unset PT_NETWORK PT_OFFLINE_NIC PT_NET_TEST PT_WEB_HOSTS PT_WEB_PORT
report_dir=$(python3 -B vm_storage.py)
log="$report_dir/metal-nat.log"
echo "Test report $log"
export PT_REQUIRE_METAL=1 PT_TEST_NAT=1
status=0
sh test-utm.sh 2>&1 | tee "$log" || status=$?
case "$status" in
    0) echo 'PASS: NAT, Metal display readback, overlay and triangle bridge. Guest Quartz Extreme is separate.' ;;
    77) echo 'INCOMPLETE: Metal was unavailable. See the skipped checks above.' ;;
    *) echo "FAILED: test suite exited with status $status." ;;
esac | tee -a "$log"
exit "$status"
