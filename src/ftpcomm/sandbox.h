#ifndef FTPCOMM_SANDBOX_H
#define FTPCOMM_SANDBOX_H

#include <filesystem>
#include <stdexcept>
#include <string>

namespace FtpCommEngine {

// Raised whenever a client-supplied path would resolve outside its
// sandboxed root, or is otherwise unusable (empty, absolute, embedded
// NUL, ...).
class FtpSandboxViolation : public std::runtime_error {
public:
    explicit FtpSandboxViolation(const std::string &what) : std::runtime_error(what) {}
};

// Resolves `requested_path` (as supplied by an FTP client via LIST/STOR/
// RETR) against `root` and verifies the result cannot escape `root`.
//
// Two independent defenses are combined, in order:
//   1. Pure lexical normalization (path::lexically_normal) collapses any
//      "." / ".." components syntactically, with no filesystem access --
//      this defeats "../../etc/passwd"-style traversal even when the
//      target path doesn't exist yet (e.g. a new file being STORed).
//   2. Filesystem canonicalization (weakly_canonical) then resolves any
//      symlinks in the portion of the path that does exist on disk -- this
//      defeats a symlink planted inside the sandbox pointing outside it.
//
// The final, fully-resolved path is checked component-by-component (not
// as a naive string prefix, which would wrongly accept
// "/repo/inbound/clientA" as a prefix of "/repo/inbound/clientAB") to
// confirm it still starts with the canonicalized `root`.
//
// Throws FtpSandboxViolation if the path is empty, absolute, contains a
// NUL byte, `root` cannot be resolved, or the resolved path escapes
// `root`.
std::filesystem::path resolve_and_check(const std::filesystem::path &root,
                                         const std::string &requested_path);

}  // namespace FtpCommEngine

#endif  // FTPCOMM_SANDBOX_H
