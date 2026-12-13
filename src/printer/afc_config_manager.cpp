// SPDX-License-Identifier: GPL-3.0-or-later

#include "afc_config_manager.h"

#include "i_moonraker_api.h"

#include <spdlog/spdlog.h>

AfcConfigManager::AfcConfigManager(helix::IMoonrakerAPI* api) : api_(api) {}

AfcConfigManager::AfcConfigManager(helix::IMoonrakerAPI* api, helix::LifetimeToken token)
    : api_(api), token_(std::move(token)) {}

void AfcConfigManager::load(const std::string& filename, Callback on_done) {
    if (!api_) {
        spdlog::error("[AfcConfigManager] Cannot load '{}': no API connection", filename);
        if (on_done) {
            on_done(false, "No API connection");
        }
        return;
    }

    spdlog::info("[AfcConfigManager] Loading config file: {}", filename);

    auto token = token_;
    api_->transfers().download_file(
        "config", filename,
        // Download success — runs on HttpExecutor bg thread.
        [this, token, filename, on_done](const std::string& content) {
            auto apply = [this, filename, content, on_done]() {
                spdlog::debug("[AfcConfigManager] Downloaded '{}' ({} bytes)", filename,
                              content.size());
                load_from_string(content, filename);
                if (on_done) {
                    on_done(true, "");
                }
            };
            if (token) {
                token->defer("AfcConfigManager::load_done", std::move(apply));
            } else {
                apply();
            }
        },
        // Download error — also bg thread; marshal the user callback to main.
        [token, filename, on_done](const MoonrakerError& err) {
            spdlog::error("[AfcConfigManager] Failed to download '{}': {}", filename, err.message);
            if (!on_done)
                return;
            auto msg = err.message;
            auto deliver = [on_done, msg]() { on_done(false, msg); };
            if (token) {
                token->defer("AfcConfigManager::load_err", std::move(deliver));
            } else {
                deliver();
            }
        });
}

void AfcConfigManager::save(const std::string& filename, Callback on_done) {
    if (!api_) {
        spdlog::error("[AfcConfigManager] Cannot save '{}': no API connection", filename);
        if (on_done) {
            on_done(false, "No API connection");
        }
        return;
    }

    std::string content = parser_.serialize();
    spdlog::info("[AfcConfigManager] Saving config file: {} ({} bytes)", filename, content.size());

    auto token = token_;
    api_->transfers().upload_file(
        "config", filename, content,
        // Upload success — runs on HttpExecutor bg thread.
        [this, token, filename, content, on_done]() {
            auto apply = [this, filename, content, on_done]() {
                spdlog::info("[AfcConfigManager] Successfully saved '{}'", filename);
                // Update baseline so discard would revert to this saved state
                original_content_ = content;
                loaded_filename_ = filename;
                dirty_ = false;
                if (on_done) {
                    on_done(true, "");
                }
            };
            if (token) {
                token->defer("AfcConfigManager::save_done", std::move(apply));
            } else {
                apply();
            }
        },
        // Upload error — also bg thread; marshal the user callback to main.
        [token, filename, on_done](const MoonrakerError& err) {
            spdlog::error("[AfcConfigManager] Failed to save '{}': {}", filename, err.message);
            if (!on_done)
                return;
            auto msg = err.message;
            auto deliver = [on_done, msg]() { on_done(false, msg); };
            if (token) {
                token->defer("AfcConfigManager::save_err", std::move(deliver));
            } else {
                deliver();
            }
        });
}

void AfcConfigManager::write_key(std::string section, std::string key, std::string value,
                                 Callback on_done) {
    if (!is_loaded()) {
        if (on_done) {
            on_done(false, "Configuration not loaded");
        }
        return;
    }
    writes_.push_back({loaded_filename_, std::move(section), std::move(key), std::move(value),
                       std::move(on_done)});
    if (writes_.size() == 1) {
        start_key_write();
    }
}

void AfcConfigManager::start_key_write() {
    const auto& edit = writes_.front();
    auto file = token_ ? std::make_shared<AfcConfigManager>(api_, *token_)
                       : std::make_shared<AfcConfigManager>(api_);
    file->load(edit.filename, [this, file](bool ok, const std::string& err) {
        const auto& edit = writes_.front();
        if (!ok || !file->parser().has_section(edit.section)) {
            finish_key_write(false, ok ? "Missing [" + edit.section + "]" : err);
            return;
        }
        file->parser().set(edit.section, edit.key, edit.value);
        file->save(edit.filename, [this, file](bool saved, const std::string& message) {
            const auto& completed = writes_.front();
            if (saved && completed.filename == loaded_filename_) {
                if (dirty_) {
                    // Keep the other draft settings private until their own save.
                    original_content_ = file->parser().serialize();
                    parser_.set(completed.section, completed.key, completed.value);
                } else {
                    load_from_string(file->parser().serialize(), completed.filename);
                }
            }
            finish_key_write(saved, message);
        });
    });
}

void AfcConfigManager::finish_key_write(bool success, const std::string& error) {
    auto callback = std::move(writes_.front().on_done);
    auto token = token_;
    // Keep the completed item at the head while dispatching its callback: a
    // reentrant write appends, but cannot start another transfer ahead of it.
    if (callback) {
        callback(success, error);
    }
    if (token && token->expired()) {
        return;
    }
    writes_.pop_front();
    if (!writes_.empty()) {
        start_key_write();
    }
}

void AfcConfigManager::load_from_string(const std::string& content, const std::string& filename) {
    original_content_ = content;
    loaded_filename_ = filename;
    dirty_ = false;
    loaded_ = true;
    parser_ = KlipperConfigParser();
    parser_.parse(content);
}

KlipperConfigParser& AfcConfigManager::parser() {
    return parser_;
}

const KlipperConfigParser& AfcConfigManager::parser() const {
    return parser_;
}

bool AfcConfigManager::has_unsaved_changes() const {
    return dirty_;
}

void AfcConfigManager::mark_dirty() {
    dirty_ = true;
}

void AfcConfigManager::discard_changes() {
    parser_ = KlipperConfigParser();
    if (!original_content_.empty()) {
        parser_.parse(original_content_);
    }
    dirty_ = false;
}

bool AfcConfigManager::is_loaded() const {
    return loaded_;
}

const std::string& AfcConfigManager::loaded_filename() const {
    return loaded_filename_;
}
