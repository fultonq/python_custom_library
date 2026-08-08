#include <string.h>
#include <ctype.h>
#include <stdlib.h>

#include "string_ops.h"

int word_count(const char *text) {
    int count = 0;
    int in_word = 0;

    while (*text) {
        if (isspace((unsigned char)*text)) {
            in_word = 0;
        } else if (!in_word) {
            in_word = 1;
            count++;
        }
        text++;
    }
    return count;
}

char *reverse(const char *text) {
    int len = strlen(text);
    char *result = (char *)malloc(len + 1);
    if (!result) return NULL;

    for (int i = 0; i < len; i++) {
        result[i] = text[len - 1 - i];
    }
    result[len] = '\0';
    return result;
}

int is_palindrome(const char *text) {
    int len = strlen(text);
    /* Build a lowercase, letters-only copy */
    char *cleaned = (char *)malloc(len + 1);
    if (!cleaned) return 0;

    int j = 0;
    for (int i = 0; i < len; i++) {
        if (isalpha((unsigned char)text[i])) {
            cleaned[j++] = tolower((unsigned char)text[i]);
        }
    }
    cleaned[j] = '\0';

    int left = 0;
    int right = j - 1;
    while (left < right) {
        if (cleaned[left] != cleaned[right]) {
            free(cleaned);
            return 0;
        }
        left++;
        right--;
    }
    free(cleaned);
    return 1;
}
