#ifndef MK61_SHORT_STRINGS_H
#define MK61_SHORT_STRINGS_H

#include <stddef.h>

#if defined(__ARM_ARCH_7EM__) || defined(MK61_STRING_TEST_BUILD)
#ifdef __cplusplus
extern "C" {
#endif

/* Classic F411 short-input paths. Call when the length is already known
 * from the buffer or the operation. See doc/measurements/classic-short-strings.md. */
char *mk61_short_strrchr(const char *text, int character);
void *mk61_short_memrchr(const void *data, int character, size_t count);
char *mk61_short_stpcpy(char *destination, const char *source);

#ifdef __cplusplus
}
#endif
#endif
#endif
