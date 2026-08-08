import string_utils


def test_word_count():
    assert string_utils.word_count("hello world") == 2
    assert string_utils.word_count("one") == 1
    assert string_utils.word_count("  spaced   out  ") == 2
    assert string_utils.word_count("") == 0


def test_reverse():
    assert string_utils.reverse("hello") == "olleh"
    assert string_utils.reverse("Python") == "nohtyP"
    assert string_utils.reverse("") == ""


def test_is_palindrome():
    assert string_utils.is_palindrome("racecar") is True
    assert string_utils.is_palindrome("A man a plan a canal Panama") is True
    assert string_utils.is_palindrome("hello") is False
    assert string_utils.is_palindrome("Was it a car or a cat I saw") is True


def test_is_palindrome_empty_string():
    # No letters to compare, so this is vacuously a palindrome.
    assert string_utils.is_palindrome("") is True
