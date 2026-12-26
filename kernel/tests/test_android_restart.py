#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise actual Zygote restart accounting with host kernel primitives."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / "kernel/feature/safemode.c").read_text()
begin = source.index("struct yz_zygote_guard {")
end = source.index("int yz_safemode_get_status(")
fixture = r'''
#include <assert.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include "uapi/yukizygisk.h"
_Static_assert(_IOC_NR(YZ_IOCTL_PREPARE_ANDROID_RESTART) !=
               _IOC_NR(YZ_IOCTL_SET_CLEAN_MNT_NS), "duplicate restart ioctl number");
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#define U64_MAX UINT64_MAX
#define NSEC_PER_SEC 1000000000ULL
static u64 now_ns = 1000 * NSEC_PER_SEC;
static u64 ktime_get_boottime_ns(void) { return now_ns; }
struct task_struct {
    int tgid, exit_state;
    u64 start_boottime;
    struct task_struct *group_leader;
} process = { .start_boottime = 1, .group_leader = &process };
static struct task_struct *current = &process;
static int live_pid;
static int find_vpid(int pid) { return pid; }
static struct task_struct *pid_task(int pid, int type) {
    (void)type;
    return pid == live_pid && pid > 0 ? &process : 0;
}
#define PIDTYPE_TGID 0
#define DEFINE_SPINLOCK(name) int name
#define spin_lock_irqsave(lock, flags) ((void)(lock), (void)(flags = 0))
#define spin_unlock_irqrestore(lock, flags) ((void)(lock), (void)(flags))
#define rcu_read_lock() ((void)0)
#define rcu_read_unlock() ((void)0)
#define READ_ONCE(value) (value)
#define WRITE_ONCE(value, next) ((value) = (next))
#define pr_warn(...) ((void)0)
#define pr_info(...) ((void)0)
#define yz_copy_name(dest, length, source) do { \
    strncpy(dest, source, length - 1); (dest)[length - 1] = 0; \
} while (0)
static void yz_events_emit_safemode(u32 pid, u32 crashes) {
    (void)pid; (void)crashes;
}
''' + source[begin:end] + r'''
int main(void) {
    // Repeated intentional restarts must not accumulate three false crashes.
    for (int restart = 0; restart < 8; ++restart) {
        current->tgid = 100 + restart;
        assert(!yz_safemode_should_skip("zygote"));
        current->tgid = 200 + restart;
        assert(!yz_safemode_should_skip("zygote_secondary"));
        current->tgid = 400 + restart;
        assert(!yz_safemode_should_skip("zygote64"));
        current->tgid = 500 + restart;
        assert(!yz_safemode_should_skip("zygote32"));
        assert(yz_safemode_prepare_android_restart() == 0);
    }
    current->tgid = 300;
    assert(!yz_safemode_should_skip("zygote"));
    live_pid = 300;
    assert(yz_safemode_prepare_android_restart() == -EBUSY);
    assert(yz_zygote_guards[0].last_pid == 300);
    // A recycled PID with a different start time belongs to another task.
    current->start_boottime++;
    assert(!yz_safemode_prepare_android_restart());
    live_pid = 0;
    assert(!yz_safemode_should_skip("zygote"));
    current->tgid = 301; // An unacknowledged restart remains counted.
    assert(!yz_safemode_should_skip("zygote"));
    assert(yz_zygote_guards[0].zygote_crashes == 1);
    yz_safemode_note_exit("zygote", 301, current->start_boottime,
                          YZ_RUNTIME_STATE_INJECTED, 0, NSEC_PER_SEC);
    assert(!yz_safemode_prepare_android_restart());
    assert(yz_zygote_guards[0].zygote_crashes == 1);
    current->tgid = 302;
    assert(!yz_safemode_should_skip("zygote"));
    assert(yz_zygote_guards[0].zygote_crashes == 1);
    now_ns += YZ_ZYGOTE_CRASH_WINDOW_NS + 1;
    current->tgid = 303;
    assert(!yz_safemode_should_skip("zygote"));
    assert(yz_zygote_guards[0].zygote_crashes == 1);
    current->tgid = 304;
    assert(!yz_safemode_should_skip("zygote"));
    current->tgid = 305;
    assert(yz_safemode_should_skip("zygote"));
    assert(yz_safemode_is_active());
    assert(yz_safemode_prepare_android_restart() == -EPERM);
    assert(yz_safemode_is_active());
}
'''
with tempfile.TemporaryDirectory(prefix="yz-restart-accounting-") as temporary:
    path = Path(temporary)
    (path / "test.c").write_text(fixture)
    subprocess.run([
        os.environ.get("CC", "gcc"), "-std=gnu11", "-O1", "-g",
        "-fsanitize=address,undefined", "-I" + str(root / "kernel"),
        str(path / "test.c"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
print("PASS: intentional restarts preserve crash history and active safe mode")
