/* SPDX-License-Identifier: Apache-2.0 */
/*
 * YukiZygisk - Stable module catalog.
 *
 * License: Apache-2.0
 *
 * Author: Rouyashiki Developers
 */
#pragma once

#include "userspace/common/runtime_guard.h"
#include "uapi/yukizygisk.h"
#include <cstdint>
#include <string>
#include <vector>

namespace yukizygisk::catalog {

inline bool is_live_android_consumer(const yz_runtime_record &record,
                                     uint8_t abi) {
  // Every native module keeps its catalog identity and index across a refresh,
  // including ordinary ZN injections such as Sui's adbd (not only early-native).
  return record.abi == abi && record.kind == YZ_RUNTIME_KIND_ZYGOTE &&
         record.module_id[0] == '\0' &&
         (record.state == YZ_RUNTIME_STATE_REDIRECTED ||
          record.state == YZ_RUNTIME_STATE_INJECTED);
}

struct Entry {
  uint32_t kind = 0;
  uint32_t target_type = 0;
  bool has_companion = false;
  std::string id;
  std::string target;
  std::string library;
  std::string manifest;
  std::string library_sha256;
  std::string manifest_sha256;
  std::string library_identity;
};

std::string sha256(const std::string &text);
bool fingerprint_file(const std::string &path, std::string *digest,
                      std::string *identity = nullptr);

class Catalog {
public:
  bool initialize(const std::string &directory, uint32_t abi,
                  const std::string &boot, int lifetime_lock,
                  bool live_consumers, std::vector<Entry> *entries,
                  const yz_runtime_guard *guard = nullptr,
                  yz_runtime_property_reader read = yz_runtime_property);
  bool publish();
  bool replace(std::vector<Entry> *entries);
  // Only Zygisk entries may change after all Android consumers have stopped.
  // Native services can survive an Android restart and keep their old indices.
  bool restart_android(std::vector<Entry> *entries, bool live_consumers,
                       const yz_runtime_guard &guard,
                       yz_runtime_property_reader read = yz_runtime_property);
  bool validate_library_fd(const std::string &path, int fd);
  [[nodiscard]] bool frozen() const { return published_; }
  [[nodiscard]] bool reboot_required() const { return reboot_required_; }
  [[nodiscard]] const std::string &digest() const { return digest_; }
  [[nodiscard]] int error() const { return last_error_; }

private:
  bool save(const std::vector<Entry> &entries, bool published);
  bool failure(int error, bool reboot = false);
  static bool fingerprints(std::vector<Entry> *entries);
  std::string directory_;
  std::string boot_;
  uint32_t abi_ = 0;
  int lifetime_lock_ = -1;
  std::vector<Entry> entries_;
  std::string digest_;
  bool published_ = false;
  bool marker_confirmed_ = false;
  bool reboot_required_ = false;
  bool verified_ = false;
  int last_error_ = 0;
};

} // namespace yukizygisk::catalog
