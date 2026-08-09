#include "sandbox.h"

namespace FtpCommEngine {

namespace fs = std::filesystem;

std::filesystem::path resolve_and_check(const std::filesystem::path &root,
                                         const std::string &requested_path) {
    if (requested_path.empty()) {
        throw FtpSandboxViolation("empty path");
    }
    if (requested_path.find('\0') != std::string::npos) {
        throw FtpSandboxViolation("invalid path (embedded NUL byte)");
    }

    fs::path requested(requested_path);
    if (requested.is_absolute()) {
        throw FtpSandboxViolation("absolute paths are not allowed: " + requested_path);
    }

    std::error_code ec;
    fs::path canonical_root = fs::canonical(root, ec);
    if (ec) {
        throw FtpSandboxViolation("sandbox root does not exist: " + root.string());
    }

    // Lexical normalization first: collapses ".."/"." purely syntactically,
    // regardless of what exists on disk.
    fs::path candidate = (canonical_root / requested).lexically_normal();

    // Then filesystem canonicalization: resolves symlinks for whatever
    // portion of the (now dot-dot-free) path actually exists.
    fs::path resolved = fs::weakly_canonical(candidate, ec);
    if (ec) {
        throw FtpSandboxViolation("failed to resolve path: " + requested_path);
    }

    auto root_it = canonical_root.begin();
    auto resolved_it = resolved.begin();
    for (; root_it != canonical_root.end(); ++root_it, ++resolved_it) {
        if (resolved_it == resolved.end() || *resolved_it != *root_it) {
            throw FtpSandboxViolation("path escapes sandbox: " + requested_path);
        }
    }

    return resolved;
}

}  // namespace FtpCommEngine
