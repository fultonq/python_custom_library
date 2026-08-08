import sys

import string_utils


def main() -> None:
    text = " ".join(sys.argv[1:]) or "A man a plan a canal Panama"
    print(f"text: {text!r}")
    print(f"word_count: {string_utils.word_count(text)}")
    print(f"reverse: {string_utils.reverse(text)!r}")
    print(f"is_palindrome: {string_utils.is_palindrome(text)}")
