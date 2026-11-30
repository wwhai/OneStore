#include "os_native_log.h"
#include "os_store.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define OS_NATIVE_LOG_SIZE 512u

#if defined(_WIN64) && defined(__GNUC__) && !defined(__clang__)
typedef __builtin_sysv_va_list os_native_va_list_t;

typedef enum {
    OS_NATIVE_LEN_NONE, OS_NATIVE_LEN_HH, OS_NATIVE_LEN_H, OS_NATIVE_LEN_L,
    OS_NATIVE_LEN_LL, OS_NATIVE_LEN_J, OS_NATIVE_LEN_Z, OS_NATIVE_LEN_T,
    OS_NATIVE_LEN_BIG_L
} os_native_length_t;

#define OS_NATIVE_PRINT(value) do { \
    if (width_star && precision_star) \
        count = snprintf(destination, available, spec, width, precision, (value)); \
    else if (width_star) \
        count = snprintf(destination, available, spec, width, (value)); \
    else if (precision_star) \
        count = snprintf(destination, available, spec, precision, (value)); \
    else \
        count = snprintf(destination, available, spec, (value)); \
} while (0)

static int os_native_vformat(char *buffer, size_t capacity, const char *format,
                             os_native_va_list_t args)
{
    const char *cursor = format;
    size_t used = 0;
    if (capacity == 0) return -1;
    while (*cursor != '\0') {
        const char *start, *length_start;
        os_native_length_t length = OS_NATIVE_LEN_NONE;
        bool width_star = false, precision_star = false;
        bool has_flags = false, has_width = false, has_precision = false;
        int width = 0, precision = 0, count = 0;
        char conversion, spec[64], *destination;
        size_t prefix, suffix, available, position;
        if (*cursor != '%') {
            if (used < capacity - 1) buffer[used] = *cursor;
            if (used == INT_MAX) return -1;
            used++;
            cursor++;
            continue;
        }
        start = cursor++;
        if (*cursor == '%') {
            if (used < capacity - 1) buffer[used] = '%';
            if (used == INT_MAX) return -1;
            used++;
            cursor++;
            continue;
        }
        while (*cursor != '\0' && strchr("-+ #0", *cursor) != NULL) {
            has_flags = true;
            cursor++;
        }
        if (*cursor == '*') {
            width_star = has_width = true;
            cursor++;
        } else {
            while (*cursor >= '0' && *cursor <= '9') {
                has_width = true;
                cursor++;
            }
        }
        if (*cursor == '.') {
            has_precision = true;
            cursor++;
            if (*cursor == '*') {
                precision_star = true;
                cursor++;
            } else {
                while (*cursor >= '0' && *cursor <= '9') cursor++;
            }
        }
        length_start = cursor;
        if (*cursor == 'h') {
            cursor++;
            if (*cursor == 'h') { length = OS_NATIVE_LEN_HH; cursor++; }
            else length = OS_NATIVE_LEN_H;
        } else if (*cursor == 'l') {
            cursor++;
            if (*cursor == 'l') { length = OS_NATIVE_LEN_LL; cursor++; }
            else length = OS_NATIVE_LEN_L;
        } else if (*cursor == 'j') { length = OS_NATIVE_LEN_J; cursor++; }
        else if (*cursor == 'z') { length = OS_NATIVE_LEN_Z; cursor++; }
        else if (*cursor == 't') { length = OS_NATIVE_LEN_T; cursor++; }
        else if (*cursor == 'L') { length = OS_NATIVE_LEN_BIG_L; cursor++; }
        conversion = *cursor;
        if (conversion == '\0') return -1;
        cursor++;
        prefix = (size_t)(length_start - start);
        suffix = (size_t)((cursor - 1) - length_start);
        if (prefix + suffix + 3 > sizeof(spec)) return -1;
        memcpy(spec, start, prefix);
        position = prefix;
        if (length == OS_NATIVE_LEN_L && strchr("diouxX", conversion) != NULL) {
            spec[position++] = 'l';
            spec[position++] = 'l';
        } else {
            memcpy(spec + position, length_start, suffix);
            position += suffix;
        }
        spec[position++] = conversion;
        spec[position] = '\0';
        if (width_star) width = __builtin_va_arg(args, int);
        if (precision_star) precision = __builtin_va_arg(args, int);
        destination = buffer + (used < capacity ? used : capacity - 1);
        available = used < capacity ? capacity - used : 1;
        if (conversion == 'd' || conversion == 'i') {
            switch (length) {
            case OS_NATIVE_LEN_NONE: case OS_NATIVE_LEN_H: case OS_NATIVE_LEN_HH:
                OS_NATIVE_PRINT(__builtin_va_arg(args, int)); break;
            case OS_NATIVE_LEN_L: case OS_NATIVE_LEN_LL:
                OS_NATIVE_PRINT(__builtin_va_arg(args, long long)); break;
            case OS_NATIVE_LEN_J: OS_NATIVE_PRINT(__builtin_va_arg(args, intmax_t)); break;
            case OS_NATIVE_LEN_Z: case OS_NATIVE_LEN_T:
                OS_NATIVE_PRINT(__builtin_va_arg(args, ptrdiff_t)); break;
            default: return -1;
            }
        } else if (strchr("ouxX", conversion) != NULL) {
            switch (length) {
            case OS_NATIVE_LEN_NONE: case OS_NATIVE_LEN_H: case OS_NATIVE_LEN_HH:
                OS_NATIVE_PRINT(__builtin_va_arg(args, unsigned int)); break;
            case OS_NATIVE_LEN_L: case OS_NATIVE_LEN_LL:
                OS_NATIVE_PRINT(__builtin_va_arg(args, unsigned long long)); break;
            case OS_NATIVE_LEN_J: OS_NATIVE_PRINT(__builtin_va_arg(args, uintmax_t)); break;
            case OS_NATIVE_LEN_Z: case OS_NATIVE_LEN_T:
                OS_NATIVE_PRINT(__builtin_va_arg(args, size_t)); break;
            default: return -1;
            }
        } else if (strchr("fFeEgGaA", conversion) != NULL) {
            if (length == OS_NATIVE_LEN_BIG_L)
                OS_NATIVE_PRINT(__builtin_va_arg(args, long double));
            else if (length == OS_NATIVE_LEN_NONE || length == OS_NATIVE_LEN_L)
                OS_NATIVE_PRINT(__builtin_va_arg(args, double));
            else return -1;
        } else if (conversion == 'c' && length == OS_NATIVE_LEN_NONE) {
            OS_NATIVE_PRINT(__builtin_va_arg(args, int));
        } else if (conversion == 's' && length == OS_NATIVE_LEN_NONE) {
            const char *text = __builtin_va_arg(args, const char *);
            if (text == NULL) return -1;
            OS_NATIVE_PRINT(text);
        } else if (conversion == 'p' && length == OS_NATIVE_LEN_NONE) {
            OS_NATIVE_PRINT(__builtin_va_arg(args, void *));
        } else if (conversion == 'n' && !has_flags && !has_width && !has_precision) {
            switch (length) {
            case OS_NATIVE_LEN_NONE: {
                int *value = __builtin_va_arg(args, int *);
                if (value == NULL) return -1;
                *value = (int)used;
                break;
            }
            case OS_NATIVE_LEN_HH: {
                signed char *value = __builtin_va_arg(args, signed char *);
                if (value == NULL) return -1;
                *value = (signed char)used;
                break;
            }
            case OS_NATIVE_LEN_H: {
                short *value = __builtin_va_arg(args, short *);
                if (value == NULL) return -1;
                *value = (short)used;
                break;
            }
            case OS_NATIVE_LEN_L: case OS_NATIVE_LEN_LL: {
                int64_t *value = __builtin_va_arg(args, int64_t *);
                if (value == NULL) return -1;
                *value = (int64_t)used;
                break;
            }
            case OS_NATIVE_LEN_J: {
                intmax_t *value = __builtin_va_arg(args, intmax_t *);
                if (value == NULL) return -1;
                *value = (intmax_t)used;
                break;
            }
            case OS_NATIVE_LEN_Z: case OS_NATIVE_LEN_T: {
                ptrdiff_t *value = __builtin_va_arg(args, ptrdiff_t *);
                if (value == NULL) return -1;
                *value = (ptrdiff_t)used;
                break;
            }
            default: return -1;
            }
            continue;
        } else return -1;
        if (count < 0 || (size_t)count > (size_t)INT_MAX - used) return -1;
        used += (size_t)count;
    }
    buffer[used < capacity ? used : capacity - 1] = '\0';
    return (int)used;
}

#undef OS_NATIVE_PRINT
#endif

void ONENB_CALL os_pal_native_log(int level, const char *format, ...)
{
    const os_pal_t *provider = os_pal_default();
    const os_pal_native_context_t *context = provider != NULL &&
        provider->thread_context_get != NULL
        ? (const os_pal_native_context_t *)provider->thread_context_get() : NULL;
    const os_pal_t *pal = context != NULL ? context->pal : provider;
    char buffer[OS_NATIVE_LOG_SIZE];
    int result;
    if (pal == NULL || pal->log == NULL) return;
    if (context == NULL || format == NULL) {
        pal->log(3, "OneNB", "Invalid native log context or format (%d)", OS_ERR_INVALID_ARG);
        return;
    }
#if defined(_WIN64) && defined(__GNUC__) && !defined(__clang__)
    {
        os_native_va_list_t args;
        __builtin_sysv_va_start(args, format);
        result = os_native_vformat(buffer, sizeof(buffer), format, args);
        __builtin_sysv_va_end(args);
    }
#else
    {
        va_list args;
        va_start(args, format);
        result = vsnprintf(buffer, sizeof(buffer), format, args);
        va_end(args);
    }
#endif
    if (result < 0)
        pal->log(3, "OneNB", "Invalid or unsupported native log format (%d)", OS_ERR_UNSUPPORTED);
    else
        pal->log(level, "OneNB", "%s%s", buffer,
                 (size_t)result >= sizeof(buffer) ? " [truncated]" : "");
}
