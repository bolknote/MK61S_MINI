#ifndef AW_DISPLAY_PLAN_H
#define AW_DISPLAY_PLAN_H
#include "display_compact.h"
#include "text.h"

/* SD builds place the schedule before the font in AWTEXT.BIN. All
 * fields have fixed widths and contain no pointers. The APP validates
 * the complete file before copying this prefix to aligned storage.
 * The first frame of a run is a reference. When runs share a frame,
 * the earlier run draws it and leaves the binding for the next run.
 * Defer the comparison snapshot only within a verified chain. */
typedef struct {
    uint16_t frame;
    uint8_t length, hash, first, count, lead, defer;
} aw_patch;
typedef struct {
    uint8_t signature[4];
    uint32_t cut_hashes[50];
    aw_patch patch[11];
    aw_display_window cut_windows[50];
    uint32_t exit_hashes[8];
    uint8_t ranges[8][3];
    aw_display_window exit_windows[27];
    uint16_t hidden[8];
} aw_display_plan;

#if AW_PLAN_BYTES
#if defined(__cplusplus)
static_assert(sizeof(aw_display_plan) == AW_PLAN_BYTES, "invalid render plan size");
#else
_Static_assert(sizeof(aw_display_plan) == AW_PLAN_BYTES, "invalid render plan size");
#endif
extern const aw_display_plan *aw_plan_ref;
#define aw_plan (*aw_plan_ref)
#else
#ifdef AW_EXPORT_PLAN
const aw_display_plan aw_plan = {
#else
static const aw_display_plan aw_plan = {
#endif
    {'A', 'W', 'P', '1'},
    /* Each chain starts with one reference without windows. */
    {
        0x34eb9eebu, 0x0ef84497u, 0x0d9b2c77u, 0x9a1a4c1fu,
        0x65c8946au, 0xcf900b0au, 0x0baceef2u, 0x31af7f5du,
        0xdd53f363u, 0x61e58f63u, 0x2a432d63u, 0xa9958e63u,
        0x0f373d63u, 0xc3c43b63u, 0x87796663u, 0x9d3d5863u,
        0xc09ada63u, 0xa69cbc63u, 0x22fd7027u, 0xcc5703a3u,
        0xedba504fu, 0x62b621e3u, 0x7f79af0fu, 0x2f983723u,
        0xfbeb026bu, 0xf89dbbc7u, 0x0701ed7bu, 0xb7ddefdbu,
        0x08a38dbfu, 0x0dcb294fu, 0x87f36403u, 0x49dfeda3u,
        0xcbe36713u, 0xbf1e3527u, 0xcafc1f0bu, 0x41752213u,
        0x547f01afu, 0xa94bcb5fu, 0xf9946cd3u, 0x73c2612fu,
        0x30d0ce2bu, 0xd10b6097u, 0xca16d8d9u, 0x3520d769u,
        0xe947d7a4u, 0x00b88418u, 0xccdfe791u, 0x6d2d6d1cu,
        0xf6c2e28au, 0x3b343fa9u,
    },
    /* Reference step, length, hash, first window, count, lead ms, defer snapshot. */
    {
        {  37,  2,  0,  0, 1,  0, 0},
        { 224,  2,  2,  1, 8,  9, 0},
        { 413,  2,  4,  9, 1,  0, 0},
        { 851,  2,  6, 10, 1,  0, 0},
        {1318, 34,  8, 11, 4,  9, 0},
        {2352,  2, 42, 15, 5, 19, 0},
        {2355,  2, 44, 20, 6, 19, 1},
        {2356,  2, 45, 26, 5, 18, 1},
        {2357,  2, 46, 31, 7, 15, 1},
        {2358,  2, 47, 38, 7, 14, 1},
        {2359,  2, 48, 45, 5,  8, 0},
    },
    /* Windows for each cut, with horizontal coordinates in INDEX4 pairs. */
    {
        // 38
        {72,148,95,132},
        // 225
        {115,151,0,36}, {89,108,21,128}, {60,62,26,128}, {130,154,36,167},
        {22,25,111,199}, {60,62,128,158}, {55,92,158,200}, {127,160,167,200},
        // 414
        {61,62,11,17},
        // 852
        {79,82,0,200},
        // 1319-1351: three narrow columns and a moving detail in the middle.
        {61,62,36,168}, {119,120,48,186}, {137,138,43,160}, {67,106,113,136},
        // 2353, then the continuous run at 2356..2360.
        {45,129,0,17}, {46,116,17,97}, {40,111,97,132}, {39,127,132,146},
        {39,99,146,184}, {71,112,0,22}, {36,135,22,74}, {33,122,74,119},
        {33,93,119,150}, {111,132,119,150}, {41,61,150,163}, {82,109,4,22},
        {36,135,22,71}, {33,146,71,122}, {35,72,122,133}, {37,55,133,160},
        {90,116,12,27}, {27,57,28,74}, {68,122,27,102}, {125,146,69,102},
        {46,84,102,132}, {101,144,102,122}, {37,63,132,166}, {27,56,29,73},
        {69,85,29,67}, {85,119,12,90}, {129,145,69,90}, {37,64,106,166},
        {64,110,90,110}, {110,143,90,122}, {77,84,5,9}, {71,79,45,65},
        {84,117,35,80}, {85,140,80,121}, {40,52,129,163},
    },
    /* Exit frame hashes, 2453 to 2460. */
    {
        0xD732AB3Fu, 0x25E314D7u, 0x3F5A33BFu, 0x20EF59EFu,
        0xC884C9EFu, 0x2769D4CFu, 0x0F876EC7u, 0x147A5857u,
    },
    /* First window, window count and lead in milliseconds. */
    {
        {0, 4, 17}, {4, 8, 20}, {4, 8, 20}, {4, 8, 20},
        {12, 8, 20}, {20, 7, 15}, {20, 7, 14}, {20, 7, 12},
    },
    /* Exit windows. */
    {
        /* 2453 */
        {89,125,7,80}, {85,102,80,112}, {55,86,112,131}, {75,128,139,200},
        /* 2454..2456 */
        {89,98,9,44}, {98,118,37,70}, {118,125,12,48}, {95,106,70,89},
        {73,99,89,121}, {55,60,124,137}, {87,128,137,151}, {69,122,151,200},
        /* 2457 */
        {92,100,9,46}, {100,117,42,89}, {117,125,14,43}, {75,99,89,121},
        {57,60,130,140}, {87,90,137,171}, {126,128,145,153}, {76,106,171,200},
        /* 2458..2460 */
        {89,98,7,40}, {98,118,37,71}, {118,125,10,48}, {57,63,133,146},
        {87,90,144,174}, {126,128,147,159}, {76,106,177,200},
    },
    {5, 2299, 2304, 2337, 2354, 2355, 2372, 2373},
};
#endif
#endif
