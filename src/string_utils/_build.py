"""cffi API-mode build script: compiles string_ops.c into a real C extension."""

import os

from cffi import FFI

ffibuilder = FFI()

ffibuilder.cdef("""
    int word_count(const char *text);
    char *reverse(const char *text);
    int is_palindrome(const char *text);
    void free(void *ptr);
""")

_abs_src_dir = os.path.dirname(os.path.abspath(__file__))
_project_root = os.path.abspath(os.path.join(_abs_src_dir, "..", ".."))
_rel_src_dir = os.path.relpath(_abs_src_dir, _project_root)

ffibuilder.set_source(
    "string_utils._string_ops",
    """
    #include "string_ops.h"
    """,
    # `sources` must stay relative to the project root (setuptools rejects
    # absolute Extension sources); `include_dirs` must be absolute because
    # the compiler subprocess isn't run from the project root.
    sources=[os.path.join(_rel_src_dir, "string_ops.c")],
    include_dirs=[_abs_src_dir],
)

if __name__ == "__main__":
    ffibuilder.compile(verbose=True)
