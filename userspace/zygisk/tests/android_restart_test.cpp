/* SPDX-License-Identifier: Apache-2.0 */
// Exercise real catalog persistence, library replacement and stopped-runtime
// guards.
#include "userspace/zygisk/daemon/catalog.hpp"
#include "userspace/zygisk/daemon/zygiskd.hpp"
#include "userspace/zygisk/daemon_health.hpp"

#include <cassert>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;
namespace catalog = yukizygisk::catalog;
static bool stopped = true;
static uint32_t serial = 10;
static unsigned reads = 0;
static unsigned resume_at = 0;

static int property(const char *name, char *value, uint32_t *version) {
  ++reads;
  if (resume_at && reads >= resume_at)
    ++serial;
  *version = serial;
  const char *text = !strcmp(name, "ro.zygote")            ? "zygote64_32"
                     : !strcmp(name, "sys.boot_completed") ? "0"
                     : stopped                             ? "stopped"
                                                           : "running";
  strcpy(value, text);
  return 0;
}

static void replace(const fs::path &path, const char *bytes) {
  const auto candidate = path.string() + ".new";
  std::ofstream(candidate) << bytes;
  fs::rename(candidate, path);
}

int main() {
  static_assert(static_cast<uint8_t>(zygiskd::Request::RestartAndroid) ==
                yukizygisk::health::kRestartAndroidRequest);
  assert(geteuid() ==
         0); // run with unshare -Ur; production checks root ownership
  yz_runtime_record survivor{};
  survivor.abi = YZ_RUNTIME_ABI_64;
  survivor.state = YZ_RUNTIME_STATE_INJECTED;
  survivor.kind = YZ_RUNTIME_KIND_NATIVE;
  strcpy(survivor.process, "/apex/com.android.adbd/bin/adbd");
  // Sui's ordinary ZN adbd survives Android restart with flags == 0. It must
  // not block Zygisk replacement; native catalog entries are preserved below.
  assert(!catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_64));
  survivor.flags = YZ_RUNTIME_F_EARLY_NATIVE;
  assert(!catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_64));
  survivor.flags = 0;
  survivor.kind = YZ_RUNTIME_KIND_ZYGOTE;
  assert(catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_64));
  assert(!catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_32));
  survivor.state = YZ_RUNTIME_STATE_REDIRECTED;
  assert(catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_64));
  survivor.state = YZ_RUNTIME_STATE_EXITED;
  assert(!catalog::is_live_android_consumer(survivor, YZ_RUNTIME_ABI_64));
  char temporary[] = "/tmp/yuki-android-restart-XXXXXX";
  assert(mkdtemp(temporary));
  fs::path directory = temporary;
  fs::permissions(directory, fs::perms::owner_all);
  const int lock =
      open((directory / "daemon.lock").c_str(), O_CREAT | O_RDWR, 0600);
  assert(lock >= 0);
  const std::string boot = "00112233-4455-4677-8899-aabbccddeeff";
  replace(directory / "wekit.so", "old wekit");
  replace(directory / "vector.so", "old vector");
  replace(directory / "native.so", "persistent native service");
  catalog::Entry wekit, vector, native;
  wekit.kind = vector.kind = 1;
  wekit.id = "wekit";
  wekit.library = (directory / "wekit.so").string();
  vector.id = "vector";
  vector.library = (directory / "vector.so").string();
  native.kind = 2;
  native.id = "native";
  native.library = (directory / "native.so").string();
  auto native2 = native;
  native2.id = "native2";
  native2.kind = 3;
  std::vector<catalog::Entry> entries{wekit, vector, native, native2};
  catalog::Catalog active;
  assert(active.initialize(directory, 2, boot, lock, false, &entries));
  assert(active.publish());
  const auto old_digest = active.digest();
  const int old_library = open(wekit.library.c_str(), O_RDONLY);
  assert(old_library >= 0 &&
         active.validate_library_fd(wekit.library, old_library));

  // Hot-installing a module with identical native library bytes replaces its
  // inode/timestamps without changing its catalog SHA-256.
  replace(wekit.library, "old wekit");
  const int hot_library = open(wekit.library.c_str(), O_RDONLY);
  struct stat hot_status{};
  assert(fstat(hot_library, &hot_status) == 0);
  assert(active.observe_library_image(wekit.library, hot_status,
                                      catalog::sha256("old wekit"), true));
  assert(active.digest() == old_digest);
  assert(hot_library >= 0 &&
         active.validate_library_fd(wekit.library, hot_library));
  assert(lseek(hot_library, 0, SEEK_CUR) == 0);
  assert(!active.reboot_required());
  assert(active.replace(&entries) && !active.reboot_required());
  // Even with identical content, an unlinked stale fd must still be rejected.
  catalog::Catalog unlinked_check;
  assert(unlinked_check.initialize(directory, 2, boot, lock, false, &entries));
  assert(unlinked_check.publish());
  assert(!unlinked_check.validate_library_fd(wekit.library, old_library) &&
         errno == ESTALE && !unlinked_check.reboot_required());
  assert(unlinked_check.publish());
  close(hot_library);

  replace(wekit.library, "updated wekit");
  replace(vector.library, "updated vector");
  // Live updates keep published slots, even if the next scan is reordered.
  entries = {vector, wekit, native2, native};
  std::vector<std::string> changed;
  assert(active.replace(&entries, &changed) && !active.reboot_required());
  assert(changed.size() == 2 && entries[0].id == "wekit" &&
         entries[1].id == "vector" && entries[2].id == "native");
  const auto hot_digest = active.digest();
  assert(hot_digest != old_digest);
  replace(wekit.library, "staged wekit");
  yz_runtime_guard guard{};
  assert(!yz_runtime_guard_capture(&guard, property));
  assert(!active.restart_android(&entries, true, guard, property) &&
         errno == EBUSY);
  assert(!active.restart_android(&entries, false, {}, property) &&
         errno == EBUSY);
  stopped = false;
  assert(!active.restart_android(&entries, false, guard, property));
  stopped = true;
  ++serial; // start/stop between two checks must also be rejected
  assert(!active.restart_android(&entries, false, guard, property));
  assert(!yz_runtime_guard_capture(&guard, property));
  resume_at = reads + 5; // resume during fingerprinting, before commit
  assert(!active.restart_android(&entries, false, guard, property));
  resume_at = 0;
  assert(!yz_runtime_guard_capture(&guard, property));
  replace(native.library, "changed native service");
  assert(!active.restart_android(&entries, false, guard, property) &&
         errno == ESTALE);
  assert(active.digest() == hot_digest);
  replace(native.library, "persistent native service");

  entries = {wekit, native2, vector,
             native}; // Directory iteration can reorder entries.
  assert(active.restart_android(&entries, false, guard, property));
  assert(entries[2].id == "native" && entries[3].id == "native2");
  assert(active.frozen() && !active.reboot_required());
  assert(active.digest() != hot_digest);
  const int new_library = open(wekit.library.c_str(), O_RDONLY);
  assert(new_library >= 0 &&
         active.validate_library_fd(wekit.library, new_library));
  assert(!active.validate_library_fd(wekit.library, old_library));
  // A stale FD must not prevent a repeated stopped-stage refresh.
  assert(active.restart_android(&entries, false, guard, property));
  assert(!active.reboot_required());
  catalog::Catalog recovered;
  assert(recovered.initialize(directory, 2, boot, lock, false, &entries));
  assert(recovered.digest() == active.digest());

  // Module addition/removal is safe at the same boundary as binary replacement.
  entries = {vector, native, native2};
  assert(active.restart_android(&entries, false, guard, property));
  entries = {wekit, vector, native, native2};
  assert(active.restart_android(&entries, false, guard, property));
  replace(vector.library, "next vector update after daemon loss");
  catalog::Catalog ordinary_recovery;
  assert(ordinary_recovery.initialize(directory, 2, boot, lock, false, &entries));
  assert(ordinary_recovery.digest() != active.digest());
  // Only a guarded recovery can discard a removed published slot.
  fs::remove(wekit.library);
  entries = {vector, native2, native};
  catalog::Catalog missing;
  assert(!missing.initialize(directory, 2, boot, lock, false, &entries));
  replace(native.library, "unexpected native change");
  catalog::Catalog changed_native;
  assert(!changed_native.initialize(directory, 2, boot, lock, false, &entries,
                                    &guard, property) && errno == ESTALE);
  replace(native.library, "persistent native service");
  catalog::Catalog stopped_recovery;
  assert(stopped_recovery.initialize(directory, 2, boot, lock, false, &entries,
                                     &guard, property));
  assert(entries.size() == 3 && entries[0].id == "vector" &&
         entries[1].id == "native" && entries[2].id == "native2");
  assert(stopped_recovery.publish());
  close(new_library);
  close(old_library);
  close(lock);
  fs::remove_all(directory);
  puts("PASS: updated libraries, native index preservation, persistence and "
       "runtime guards");
}
