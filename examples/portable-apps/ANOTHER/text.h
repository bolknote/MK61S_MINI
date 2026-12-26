#ifndef MK61_ANOTHER_TEXT_H
#define MK61_ANOTHER_TEXT_H
#include <stdint.h>
#ifndef AW_PLAN_BYTES
#define AW_PLAN_BYTES 0
#endif
#ifdef AW_TEXT_HASH
extern const uint8_t *aw_font;
#else
extern const uint8_t aw_font[];
#endif
const char *aw_text(uint16_t id);
#endif
