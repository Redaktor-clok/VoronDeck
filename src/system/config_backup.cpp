// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config_backup.h"

#include "app_constants.h"
#include "helix_fs.h"
#include "runtime_config.h"
#include "spdlog/spdlog.h"
#include "text_io.h"

#include <cerrno>
#include <cstring>
#include <optional>
#include <sys/stat.h>

namespace hfs = helix::fs;

namespace helix::config_backup {

#ifdef __linux__
bool owns_rolling_backups(const std::string& current_link, const std::string& executable) {
    struct stat link_stat {};
    if (::lstat(current_link.c_str(), &link_stat) != 0) {
        return errno == ENOENT; // Unmanaged installations keep their existing backup behavior.
    }
    // Both service backends launch binaries from current/bin. Recheck the link on each
    // write so an older process loses ownership as soon as the updater switches releases.
    const auto running = hfs::canonical(executable);
    struct stat active_bin {};
    struct stat running_bin {};
    return running && ::stat((current_link + "/bin").c_str(), &active_bin) == 0 &&
           ::stat(std::string(hfs::parent_path(*running)).c_str(), &running_bin) == 0 &&
           active_bin.st_dev == running_bin.st_dev && active_bin.st_ino == running_bin.st_ino;
}
#endif

using app_constants::update::config_backup_fallback;
using app_constants::update::config_backup_primary;
using app_constants::update::env_backup_fallback;
using app_constants::update::env_backup_primary;
using app_constants::update::legacy_config_backup_fallback;
using app_constants::update::legacy_config_backup_primary;

/// Whether the rolling-backup tiers apply to this run.
///
/// The backup tiers (/var/lib/helixscreen/, $HOME/.helixscreen/) belong to the
/// REAL printer config.  Test mode declares its own config — config/settings-test.json
/// — and must stay there, so the production tiers are off-limits in both
/// directions: reading them would restore a stale real config over a missing
/// test config, and writing them would clobber the user's rolling backup with
/// test data.  A missing test config falls back to normal defaults instead.
static bool backups_enabled() {
#if !defined(HELIX_SPLASH_ONLY) && !defined(HELIX_WATCHDOG)
    auto* rt = get_runtime_config();
    if (rt && rt->is_test_mode())
        return false;
#endif
    return true;
}

bool writes_backups() {
    if (!backups_enabled()) {
        return false;
    }
#ifdef __linux__
    static const std::string current_link =
        app_constants::update::sanitize_home(std::getenv("HOME")) +
        "/.local/share/vorondeck/current";
    return helix::config_backup::owns_rolling_backups(current_link, "/proc/self/exe");
#else
    return true;
#endif
}

/// Backup search paths in priority order (primary, fallback, legacy primary, legacy fallback).
/// Used by restore_from_backup() and find_backup() calls throughout init().
/// Empty in test mode — see backups_enabled().
std::vector<std::string> config_search_paths() {
    if (!backups_enabled())
        return {};
    return {config_backup_primary(), config_backup_fallback(), legacy_config_backup_primary(),
            legacy_config_backup_fallback()};
}

/// Env-file backup search paths in priority order (primary, fallback).
/// Empty in test mode — see backups_enabled().
std::vector<std::string> env_search_paths() {
    if (!backups_enabled())
        return {};
    return {env_backup_primary(), env_backup_fallback()};
}

bool write_backup_file(const std::string& src_path, const std::string& backup_path) {
    struct stat st {};
    if (stat(src_path.c_str(), &st) != 0) {
        return false; // Source doesn't exist, nothing to back up
    }

    // Ensure parent directory exists (create if needed for $HOME fallback)
    std::string parent{hfs::parent_path(backup_path)};
    if (!parent.empty() && !hfs::exists(parent)) {
        if (!hfs::create_directories(parent)) {
            return false;
        }
    }

    const auto data = helix::text_io::read_file(src_path);
    if (!data || !helix::text_io::write_file_atomic(backup_path, *data)) {
        // Demoted to debug — write_rolling_backup() warns once if BOTH primary
        // and fallback fail. A primary-only failure (typical in dev: /var/lib
        // not writable, $HOME fallback succeeds) is not noteworthy.
        spdlog::debug("[Config] Backup to {} failed: {}", backup_path, std::strerror(errno));
        return false;
    }
    return true;
}

void write_rolling_backup(const std::string& src_path, const std::string& primary,
                          const std::string& fallback) {
    if (write_backup_file(src_path, primary)) {
        spdlog::trace("[Config] Backup written: {}", primary);
        return;
    }
    if (write_backup_file(src_path, fallback)) {
        spdlog::trace("[Config] Backup written (fallback): {}", fallback);
        return;
    }
    // Both failed — non-fatal, but worth knowing about.
    spdlog::warn("[Config] Backup of {} failed at both primary ({}) and fallback ({})", src_path,
                 primary, fallback);
}

std::string find_backup(const std::vector<std::string>& paths) {
    struct stat st {};
    for (const auto& p : paths) {
        if (stat(p.c_str(), &st) == 0) {
            return p;
        }
    }
    return {};
}

bool restore_from_backup(const std::string& target_path, const char* label,
                         const std::vector<std::string>& backup_paths) {
    struct stat st {};
    if (stat(target_path.c_str(), &st) == 0) {
        return false; // Target exists, no restore needed
    }

    std::string backup = find_backup(backup_paths);
    if (backup.empty()) {
        return false;
    }

    spdlog::warn("[Config] {} missing — restoring from backup: {}", label, backup);

    std::string parent_dir{hfs::parent_path(target_path)};
    if (!parent_dir.empty() && !hfs::exists(parent_dir)) {
        if (!hfs::create_directories(parent_dir)) {
            spdlog::error("[Config] Failed to create dir {}: {}", parent_dir, std::strerror(errno));
            return false;
        }
    }

    if (!hfs::copy_file(backup, target_path)) {
        spdlog::error("[Config] Failed to restore {}: {}", label, std::strerror(errno));
        return false;
    }
    spdlog::info("[Config] Restored {} from backup: {}", label, backup);
    return true;
}

void remove_backups(const std::vector<std::string>& backup_paths) {
    for (const auto& path : backup_paths) {
        if (hfs::remove(path)) {
            spdlog::info("[Config] Removed backup: {}", path);
        } else if (errno != ENOENT) {
            spdlog::warn("[Config] Failed to remove backup {}: {}", path, std::strerror(errno));
        }
    }
}

} // namespace helix::config_backup
