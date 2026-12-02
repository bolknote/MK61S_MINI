/* Shared by the resident and the two portable APP link modes. */
#include "short_strings.h"

#if defined(__ARM_ARCH_7EM__) || defined(MK61_STRING_TEST_BUILD)
#if defined(__GNUC__) && !defined(__clang__)
#define MK61_SHORT_LEAF __attribute__((noipa, optimize("Os")))
#else
#define MK61_SHORT_LEAF __attribute__((noinline))
#endif

MK61_SHORT_LEAF char *mk61_short_strrchr(const char *text, int character) {
  const unsigned char wanted = (unsigned char)character;
  const unsigned char *p = (const unsigned char *)text;
  const unsigned char *last = NULL;
  for (;;) {
    unsigned char value = *p;
    if (value == wanted) last = p;
    if (!value) return (char *)last;
    ++p;
    value = *p;
    if (value == wanted) last = p;
    if (!value) return (char *)last;
    ++p;
  }
}

MK61_SHORT_LEAF void *mk61_short_memrchr(const void *data, int character, size_t count) {
  if (!count) return NULL;
  const unsigned char *end = (const unsigned char *)data + count;
  const unsigned char wanted = (unsigned char)character;
  while (count >= 4) {
    if (*--end == wanted) return (void *)end;
    if (*--end == wanted) return (void *)end;
    if (*--end == wanted) return (void *)end;
    if (*--end == wanted) return (void *)end;
    count -= 4;
  }
  while (count--) {
    if (*--end == wanted) return (void *)end;
  }
  return NULL;
}

MK61_SHORT_LEAF char *mk61_short_stpcpy(char *destination, const char *source) {
  for (;;) {
    if (!(*destination = *source++)) return destination;
    ++destination;
    if (!(*destination = *source++)) return destination;
    ++destination;
  }
}

#undef MK61_SHORT_LEAF
#endif
