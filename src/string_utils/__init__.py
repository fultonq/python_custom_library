"""String utilities implemented in C, loaded via a compiled cffi extension."""

from string_utils._string_ops import ffi, lib


def word_count(text: str) -> int:
    """Count the number of words in a string."""
    return lib.word_count(text.encode("utf-8"))


def reverse(text: str) -> str:
    """Reverse a string."""
    result_ptr = lib.reverse(text.encode("utf-8"))
    result = ffi.string(result_ptr).decode("utf-8")
    lib.free(result_ptr)  # free the C-allocated memory
    return result


def is_palindrome(text: str) -> bool:
    """Check whether a string is a palindrome (ignoring case and non-letters)."""
    return bool(lib.is_palindrome(text.encode("utf-8")))
