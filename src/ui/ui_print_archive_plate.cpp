// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_error_reporting.h"
#include "ui_filename_utils.h"
#include "ui_print_preparation_manager.h"

#include "gcode_file_modifier.h"
#include "helix_fs.h"
#include "scope_exit.h"
#include "text_io.h"
#include "three_mf_reader.h"

#include <spdlog/spdlog.h>

#include <cctype>
#include <climits>
#include <cstdio>
#include <unistd.h>

namespace helix::ui {
namespace hfs = helix::fs;

namespace {
// Inspect only the first command on each line. Arguments, comments and embedded
// thumbnails can be arbitrarily long; consuming them needs no line buffer.
bool plate_fits_tools(const std::string& path, int tool_count) {
    auto file = text_io::open_file(path, "rb");
    if (file) {
        auto* in = file.get();
        for (int c = std::getc(in); c != EOF; c = std::getc(in)) {
            if (std::isspace(c)) {
                continue;
            }
            // Klipper accepts optional RepRap line numbers before the command.
            if (c == 'N' || c == 'n') {
                c = std::getc(in);
                if (std::isdigit(c)) {
                    do {
                        c = std::getc(in);
                    } while (std::isdigit(c));
                    while (c == ' ' || c == '\t') {
                        c = std::getc(in);
                    }
                } else {
                    if (c != EOF) {
                        std::ungetc(c, in);
                    }
                    c = 'N';
                }
            }
            if (c == 'T' || c == 't') {
                c = std::getc(in);
                if (std::isdigit(c)) {
                    int tool = 0;
                    do {
                        const int digit = c - '0';
                        tool = tool > (INT_MAX - digit) / 10 ? INT_MAX : tool * 10 + digit;
                        c = std::getc(in);
                    } while (std::isdigit(c));
                    // Klipper splits the next letter from the numeric command even
                    // without a space (e.g. T1X3), and stops at checksums/comments.
                    if (tool >= tool_count && (c == EOF || std::isspace(c) || std::isalpha(c) ||
                                               c == '_' || c == ';' || c == '*')) {
                        notify_error_tr(
                            TR_NOOP("Uses tool T{}, and this printer's last tool is T{}."), tool,
                            tool_count - 1);
                        return false;
                    }
                }
            }
            if (c != EOF && c != '\n' && c != '\r') {
                // Suppressed scanset consumes the remainder without allocating or crossing a line.
                (void)std::fscanf(in, "%*[^\r\n]");
            }
        }
        if (!std::ferror(in)) {
            return true;
        }
    }
    notify_error_tr(TR_NOOP("Could not read the selected plate's G-code. Print stopped."));
    return false;
}
} // namespace

PrintPreparationManager::RewriteResult
PrintPreparationManager::rewrite_archive_plate(const RewriteRoute& job) {
    // HTTP thread. The archive is extracted beside the other scratch copies,
    // under the prefix GCodeFileModifier::cleanup_temp_files() reaps after a
    // crash.
    const auto extract = [&job]() -> std::string {
        const std::string out =
            gcode::GCodeFileModifier::generate_temp_path(gcode::get_filename_basename(
                three_mf::extracted_gcode_name(job.file_path, job.archive_plate, true)));
        if (out.empty()) {
            helix::ui::notify_error_tr(TR_NOOP("Could not extract plate {} of {}: {}"),
                                       job.archive_plate, job.file_path,
                                       std::string("no temp directory"));
            return {};
        }
        const zip::ZipError err =
            three_mf::ThreeMfReader::extract_plate(job.local_download_path, job.archive_plate, out);
        if (err != zip::ZipError::None) {
            helix::ui::notify_error_tr(TR_NOOP("Could not extract plate {} of {}: {}"),
                                       job.archive_plate, job.file_path,
                                       std::string(zip::zip_error_name(err)));
            return {};
        }
        return out;
    };
    const helix::ScopeExit drop_archive([&job]() { hfs::remove(job.local_download_path); });

    const std::string extracted = extract();
    if (extracted.empty()) {
        return RewriteResult{RewriteResult::Kind::Failed, {}};
    }
    spdlog::info("[PrintPreparationManager] Extracted plate {} of {} to {}", job.archive_plate,
                 job.file_path, extracted);

    // A rewrite that changes nothing consumes its input, and the archive
    // itself cannot print, so the plate must outlive the rewrite. A hard link
    // keeps it at no cost in space, so the archive goes now and the disk never
    // holds both; where links are unavailable the archive stays until the
    // rewrite has answered, to extract the plate again from.
    const std::string kept = extracted + ".keep";
    const bool linked = ::link(extracted.c_str(), kept.c_str()) == 0;
    if (linked) {
        hfs::remove(job.local_download_path);
    }
    RewriteResult rewritten = job.rewrite(extracted);
    if (rewritten.kind == RewriteResult::Kind::Unchanged) {
        if (linked) {
            rewritten = {RewriteResult::Kind::Rewritten, kept};
        } else {
            const std::string again = extract();
            rewritten = again.empty() ? RewriteResult{RewriteResult::Kind::Failed, {}}
                                      : RewriteResult{RewriteResult::Kind::Rewritten, again};
        }
    } else if (linked) {
        hfs::remove(kept);
    }
    if (rewritten.kind == RewriteResult::Kind::Rewritten && job.archive_tool_count &&
        !plate_fits_tools(rewritten.modified_path, *job.archive_tool_count)) {
        hfs::remove(rewritten.modified_path);
        return {RewriteResult::Kind::Failed, {}};
    }
    return rewritten;
}

} // namespace helix::ui
