/* Exercises the ordinary APP entry with simulated PicoCalc services and the
 * user's DOS files. No board, serial port or persistent storage is changed. */
#include "mk61_app.h"
#include "../examples/portable-apps/ANOTHER/video.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *directory;
static uint8_t *buffers[5], borrowed_frame[12800];
static uint32_t now_ms, presents, audio_samples, audio_queued, releases, graphics;
#if !defined(AW_TEST_REAL_SESSION)
static uint32_t sizes[5];
#endif
static bool busy_once, ended, reject_previous, reject_borrowed, reject_background, reject_pair, split_background, reject_tail;
static bool paging, normal_started;
static bool profile_mode;
static bool cancel_loading, quit_sent, loading_text;
static unsigned graphics_sessions, key_waits;
static unsigned page_mode, page_begins, page_selects, page_shows, page_ends, legacy_page_begins;
static char debug_output[32768];static unsigned debug_size;
static bool saw_pair, saw_background, saw_head, saw_tail;
static unsigned unexpected_extra_acquisitions;
#ifdef AW_TEST_LCD_READBACK
static uint16_t mock_gram[2][320*200];static unsigned mock_page,mock_op,mock_param,mock_x,mock_xend,mock_y;
static uint8_t mock_params[4];static bool mock_active,mock_selected,mock_data;
#ifdef AW_TRACE_HOST
static unsigned visible_page, checked_frames;

uint32_t aw_host_startup_millis(void) { return now_ms / 8; }

void aw_host_check_pixels(const uint8_t *pixels, const uint16_t *palette, unsigned frame) {
    assert(frame == 2387 + checked_frames);
    for (unsigned i = 0; i < AW_VIDEO_PAGE_BYTES; ++i) {
        const uint16_t *pair = &mock_gram[visible_page][2 * i];
        assert(pair[0] == (palette[pixels[i] >> 4] ^ 0xffffu));
        assert(pair[1] == (palette[pixels[i] & 15] ^ 0xffffu));
    }
    ++checked_frames;
}
#endif
bool picocalc_lcd_test_begin(void){
#if defined(AW_TEST_LCD_READBACK_FAIL) || defined(AW_TEST_LCD_FULL_FAIL_SPI)
    return false;
#else
    assert(!mock_active);mock_active=true;return true;
#endif
}
bool picocalc_lcd_test_end(void){assert(mock_active && !mock_selected);mock_active=false;return true;}
bool picocalc_lcd_test_lines(void *ctx,bool selected,bool data){(void)ctx;assert(mock_active);mock_selected=selected;mock_data=data;return true;}
bool picocalc_lcd_test_transfer(void *ctx,uint8_t out,uint8_t *in){
    (void)ctx;assert(mock_active && mock_selected);*in=0;
    if(!mock_data){mock_op=out;mock_param=0;return true;}
    if(mock_op==0x2a || mock_op==0x2b){
        assert(mock_param<4);mock_params[mock_param++]=out;
        if(mock_param==4){unsigned a=(unsigned)mock_params[0]*256+mock_params[1],b=(unsigned)mock_params[2]*256+mock_params[3];
            if(mock_op==0x2a){assert(a<=b && b<320);mock_x=a;mock_xend=b;}else{assert(a==b);mock_y=a;}}
        return true;
    }
    assert(mock_op==0x2e && mock_x<320 && mock_y<400);
    if(mock_param++){
        const unsigned index=(mock_param-2)/2,component=(mock_param-2)%2;
        assert(mock_x+index<=mock_xend);
        const uint16_t c=mock_gram[mock_y/200][(mock_y%200)*320+mock_x+index];
        *in=(uint8_t)(component ? c : c >> 8);
    }
    return true;
}
#endif
#if defined(AW_TEST_REAL_SESSION)
extern void aw_test_buffers_begin(void);
extern unsigned aw_test_buffers_call(unsigned,mk61_service_buffer*);
extern void aw_test_buffers_end(void);
static bool prepared, reject_reservation, retry_frames, reserved;
static unsigned prepare_calls, close_calls;
static uint8_t *arena_frame;
#endif
const mk61_app_api *mk61_api;
uint32_t mk61_app_image_crc, mk61_app_current_kind;
int another_app_main(void);

static uint32_t now(void) { return now_ms++; }
static void service(void) { ++now_ms; if (audio_queued) --audio_queued; }
static uint32_t clear(void) { loading_text = false; return 1; }
static uint32_t write_text(uint32_t x, uint32_t y, const char *s, uint32_t n) {
#ifdef AW_TRACE_HOST
    if (!x && !y && n == 18 && !memcmp(s, "Preparing intro...", n)) return 1;
#endif
    if (!x && !y && n == 17 && !memcmp(s, "Loading sounds...", n)) {
        loading_text = true; return 1;
    }
    (void)x; (void)y; fprintf(stderr, "unexpected APP error: %.*s\n", (int)n, s); return 1;
}
static int32_t key_wait(void) { ++key_waits; return 0; }
static uint32_t graphics_begin(void) { ++graphics; ++graphics_sessions; return 1; }
static void graphics_end(void) { assert(graphics && !loading_text); --graphics; }
#if !defined(AW_TEST_REAL_SESSION)
static unsigned frame_buffers(void) {
    unsigned n = 0; for (unsigned i = 2; i < 5; ++i) n += buffers[i] && sizes[i] == AW_VIDEO_PAGE_BYTES;
    return n;
}
#endif
static uint32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c, void *payload) {
    (void)b; (void)c;
    if (op == MK61_SERVICE_CAPABILITIES) return MK61_SERVICE_CAP_BUFFERS | MK61_SERVICE_CAP_EXTERNAL_BUFFERS |
        MK61_SERVICE_CAP_COLOR_DISPLAY | MK61_SERVICE_CAP_TEXT_COLORS | MK61_SERVICE_CAP_FILE_BYTES | MK61_SERVICE_CAP_AUDIO_STREAM |
        MK61_SERVICE_CAP_DEBUG_IO | MK61_SERVICE_CAP_FORMAT;
    if (op == MK61_SERVICE_MICROS) return now_ms++ * 1000u;
    if (op == MK61_SERVICE_DEBUG_WRITE) {
        assert(debug_size+a<sizeof(debug_output));memcpy(debug_output+debug_size,payload,a);debug_size+=a;debug_output[debug_size]=0;return 1;
    }
    if (op == MK61_SERVICE_BUFFER) {
        mk61_service_buffer *r = payload;
#if defined(AW_TEST_REAL_SESSION)
        if (a == MK61_BUFFER_RESERVE && reject_reservation) return 0;
        if (a == MK61_BUFFER_ACQUIRE && r->access == MK61_BUFFER_DIRECT && retry_frames && prepared &&
            (r->size == AW_VIDEO_PAGE_BYTES || r->size == 2 * AW_VIDEO_PAGE_BYTES)) return 0;
        const unsigned size = r->size, result = aw_test_buffers_call(a, r);
        if (a == MK61_BUFFER_RESERVE && result) reserved = true;
        if (a == MK61_BUFFER_UNRESERVE && result) reserved = false;
        if (a == MK61_BUFFER_RELEASE && result) ++releases;
        if (a == MK61_BUFFER_ACQUIRE && result && r->access == MK61_BUFFER_DIRECT) {
            saw_pair |= size == 2 * AW_VIDEO_PAGE_BYTES;
            saw_background |= size == 6144; saw_head |= size == 4096; saw_tail |= size == 2048;
            if (reserved && size == 2 * AW_VIDEO_PAGE_BYTES) arena_frame = r->data;
            if (reserved && size == 6144) assert(arena_frame && r->data == arena_frame + 2 * AW_VIDEO_PAGE_BYTES);
        }
        return result;
#else
        if (a == MK61_BUFFER_ACQUIRE) {
            const unsigned id = r->access == MK61_BUFFER_EXTERNAL ? 1 : !buffers[2] ? 2 : !buffers[3] ? 3 : 4;
            if (r->size == 2 * AW_VIDEO_PAGE_BYTES && (reject_pair || reject_previous)) return 0;
            if (r->size == AW_VIDEO_PAGE_BYTES && frame_buffers() && reject_previous) return 0;
            if (r->size == 6144 && (reject_background || split_background || reject_tail)) return 0;
            if (r->size == 4096 && reject_background) return 0;
            if (r->size == 2048 && reject_tail) return 0;
            if (buffers[id]) { ++unexpected_extra_acquisitions; return 0; }
            buffers[id] = calloc(1, r->size); sizes[id] = r->size; r->handle = id;
            saw_pair |= r->size == 2 * AW_VIDEO_PAGE_BYTES;
            saw_background |= r->size == 6144; saw_head |= r->size == 4096; saw_tail |= r->size == 2048;
            r->storage = id == 1 ? MK61_BUFFER_PSRAM : MK61_BUFFER_SRAM;
            r->data = id == 1 ? NULL : buffers[id]; return buffers[id] != NULL;
        }
        if (!r->handle || r->handle > 4 || !buffers[r->handle]) return 0;
        if (a == MK61_BUFFER_RELEASE) { free(buffers[r->handle]); buffers[r->handle] = NULL; ++releases; return 1; }
        if (r->offset > sizes[r->handle] || r->size > sizes[r->handle] - r->offset || r->size > 4096) return 0;
        if (a == MK61_BUFFER_READ) memcpy(r->data, buffers[r->handle] + r->offset, r->size);
        else if (a == MK61_BUFFER_WRITE) memcpy(buffers[r->handle] + r->offset, r->data, r->size);
        else return 0;
        return 1;
#endif
    }
    if (op == MK61_SERVICE_FILE_BYTES) {
#ifdef AW_TEST_LCD_FULL
        if(a==MK61_FILE_BYTES_WRITE_SOURCE) {
            mk61_service_write_source *source=payload;
            assert(c==sizeof(*source) && source && source->size==128000 && !strcmp(source->name,"AWFRAME.BIN"));
#ifdef AW_TEST_LCD_FULL_FAIL_FILE
            return 0;
#else
            const char *target=getenv("AWFULL_OUTPUT");assert(target);
            FILE *out=fopen(target,"wb");assert(out);uint8_t block[512];
            for(uint32_t offset=0;offset<source->size;offset+=sizeof(block)) {
                const unsigned n=source->size-offset<sizeof(block)?source->size-offset:sizeof(block);
                assert(source->read(source->context,offset,block,n));assert(fwrite(block,1,n,out)==n);
            }
            assert(fclose(out)==0);return 1;
#endif
        }
#endif
        mk61_service_file_bytes *r = payload; char path[1024];
        if (!r->path || snprintf(path, sizeof(path), "%s/%s", directory, r->path) >= (int)sizeof(path)) return 0;
        FILE *f = fopen(path, "rb"); if (!f) return 0;
        bool ok = false;
        if (a == MK61_FILE_BYTES_STAT) {
            mk61_service_file_info *info = r->data;
            if (fseek(f, 0, SEEK_END) == 0) { memset(info, 0, sizeof(*info)); info->size = (uint32_t)ftell(f); ok = true; }
        } else if (a == MK61_FILE_BYTES_READ && r->size <= 4096)
            ok = fseek(f, r->offset, SEEK_SET) == 0 && fread(r->data, 1, r->size, f) == r->size;
        fclose(f); return ok;
    }
    if (op == MK61_SERVICE_KEYBOARD && a == MK61_SERVICE_KEY_BITMAP) {
        uint8_t *map = payload; memset(map, 0, 32);
        if (!profile_mode && !quit_sent && (cancel_loading ? loading_text : presents >= 30)) {
            map[0x1B / 8] |= 1u << (0x1B & 7); quit_sent = true;
        }
        return 1;
    }
    if (op == MK61_SERVICE_DISPLAY && a == MK61_SERVICE_DISPLAY_FRAMEBUFFER) {
        if (reject_borrowed || b != sizeof(mk61_service_framebuffer) || c || !payload || !graphics) return 0;
        *(mk61_service_framebuffer *)payload = (mk61_service_framebuffer){borrowed_frame, sizeof(borrowed_frame), 320, 320};
        return 1;
    }
    if (op == MK61_SERVICE_AUDIO_STREAM) {
        mk61_service_audio *r = payload;
#if defined(AW_TEST_REAL_SESSION)
        if (a == MK61_AUDIO_PREPARE) {
            assert(r && r->rate == 25000 && r->volume == 100 && !prepared);
            ++prepare_calls;prepared = true;return 1;
        }
        if (a == MK61_AUDIO_CLOSE) { ++close_calls;prepared = false;ended = true;return 1; }
        if (a == MK61_AUDIO_OPEN) { assert(r && r->rate == 25000 && r->volume == 100);prepared = false;return 1; }
#else
        if (a == MK61_AUDIO_CLOSE) { ended = true; return 1; }
        if (a == MK61_AUDIO_OPEN) return r && r->rate == 25000 && r->volume == 100;
#endif
        if (a == MK61_AUDIO_WRITE) {
            const unsigned room = 1024 - audio_queued;
            if (r->count > room) r->count = room;
            audio_samples += r->count; audio_queued += r->count;
        } else if (a != MK61_AUDIO_STATUS) return 0;
        r->queued = audio_queued; return 1;
    }
    if (op == MK61_SERVICE_COLOR_DISPLAY) {
#ifdef AW_TRACE_HOST
        if (a == MK61_COLOR_SPI_HZ) return *(const uint32_t *)payload;
#endif
        if (a == MK61_COLOR_END) { paging=false;return 1; }
        if (a == MK61_COLOR_PAGES_BEGIN) {
            ++legacy_page_begins;
            return page_mode == 4;
        }
        if (a == MK61_COLOR_PAGES_BEGIN_V2) {
            if(!page_mode || page_mode==4)return 0;
            assert(c==sizeof(mk61_service_color_pages) && payload);
            mk61_service_color_pages *config=payload;assert(config->top==60 && config->height==200);
            if(!page_begins++)return 2;
            paging=true;return 1;
        }
        if (a == MK61_COLOR_PAGE_SELECT || a == MK61_COLOR_PAGE_SHOW) {
            assert(paging && c==sizeof(uint32_t) && payload && *(uint32_t *)payload<2);
            if(a==MK61_COLOR_PAGE_SELECT) {++page_selects;if(page_mode==2)return 0;
#ifdef AW_TEST_LCD_READBACK
                mock_page=*(uint32_t *)payload;
#endif
            }
            else {
                ++page_shows;if(page_mode==3)return 0;
#ifdef AW_TRACE_HOST
                visible_page = *(const uint32_t *)payload;
#endif
            }
            return 1;
        }
        if (a == MK61_COLOR_PAGES_END) {assert(paging);paging=false;++page_ends;return 1;}
        if (a == MK61_COLOR_INVERT) {
            /* The timing probe uses an idempotent normal-mode request as a
             * DMA barrier; the game itself must never invert its borders. */
            assert(profile_mode && c==sizeof(uint32_t) && payload && *(uint32_t *)payload==0);
            return 1;
        }
        if (a != MK61_COLOR_PRESENT) return 0;
        mk61_service_color_frame *f = payload;
        if (!busy_once) { busy_once = true; return 2; }
        assert(!(f->x & 1) && !(f->width & 1) && f->x + f->width <= 320);
        assert(f->y >= 60 && f->y + f->height <= 260);
        assert(f->pixel_bytes == f->height * f->width / 2 && f->pixel_bytes <= MK61_COLOR_SNAPSHOT_BYTES);
        assert((f->format & ~MK61_COLOR_PRESERVE_OUTSIDE) == MK61_COLOR_INDEX4);
        if(paging) assert(f->format & MK61_COLOR_PRESERVE_OUTSIDE);
        else {assert(!!(f->format & MK61_COLOR_PRESERVE_OUTSIDE) == normal_started);normal_started=true;}
#ifdef AW_TEST_LCD_READBACK
        assert(paging && mock_page<2 && !mock_active);
        for(unsigned row=0;row<f->height;++row)for(unsigned col=0;col<f->width;++col) {
            const uint8_t pair=f->pixels[row*(f->width/2)+col/2];
            mock_gram[mock_page][(f->y-60+row)*320+f->x+col]=f->palette[(pair>>((col&1)?0:4))&15]^0xffffu;
        }
#endif
        ++presents; return 1;
    }
    return 0;
}
static int format(char *out,uint32_t size,const char *text,va_list args){return vsnprintf(out,size,text,args);}
static const mk61_app_services services = {
    MK61_APP_SERVICES_MAGIC, MK61_APP_SERVICES_VERSION, sizeof(mk61_app_services), NULL, call, NULL, format, NULL
};
static const void *query(uint32_t id, uint32_t version) {
    return id == MK61_APP_SERVICE_COMMON && version == MK61_APP_SERVICES_VERSION ? &services : NULL;
}
int main(int argc, char **argv) {
#if defined(AW_TEST_REAL_SESSION)
    if (argc != 3 || (strcmp(argv[2],"arena") && strcmp(argv[2],"arena-no-reserve") &&
                      strcmp(argv[2],"arena-screen-retry"))) return 2;
    directory=argv[1];reject_reservation=strcmp(argv[2],"arena")!=0;
    retry_frames=!strcmp(argv[2],"arena-screen-retry");aw_test_buffers_begin();
#else
    if (argc != 2 && argc != 3) { fprintf(stderr, "usage: %s DATA_DIR [no-previous|no-framebuffer|no-background|pair-fallback|split|split-tail-failure|pages|pages-select-fail|pages-show-fail|pages-legacy|cancel-loading]\n", argv[0]); return 2; }
    directory = argv[1]; reject_previous = argc == 3 && !strcmp(argv[2], "no-previous");
    reject_borrowed = argc == 3 && !strcmp(argv[2], "no-framebuffer");
    reject_background = argc == 3 && !strcmp(argv[2], "no-background");
    reject_pair = argc == 3 && !strcmp(argv[2], "pair-fallback");
    split_background = argc == 3 && !strcmp(argv[2], "split");
    reject_tail = argc == 3 && !strcmp(argv[2], "split-tail-failure");
    cancel_loading = argc == 3 && !strcmp(argv[2], "cancel-loading");
    if(argc==3 && !strcmp(argv[2],"pages"))page_mode=1;
    if(argc==3 && !strcmp(argv[2],"pages-select-fail"))page_mode=2;
    if(argc==3 && !strcmp(argv[2],"pages-show-fail"))page_mode=3;
    if(argc==3 && !strcmp(argv[2],"pages-legacy"))page_mode=4;
    if(argc==3 && !strcmp(argv[2],"profile-pages")){profile_mode=true;page_mode=1;}
    if(argc==3 && !strcmp(argv[2],"profile-baseline"))profile_mode=true;
    if (argc == 3 && !reject_previous && !reject_borrowed && !reject_background &&
        !reject_pair && !split_background && !reject_tail && !page_mode && !profile_mode && !cancel_loading) return 2;
#endif
    mk61_app_api api = {0}; api.magic = MK61_APP_API_MAGIC; api.version = MK61_APP_API_VERSION; api.struct_size = sizeof(api);
    api.millis_ms = now; api.service = service; api.display_clear = clear; api.display_write_m8 = write_text;
    api.key_wait = key_wait; api.graphics_begin = graphics_begin; api.graphics_end = graphics_end; api.query_service = query;
    mk61_api = &api;
    assert(another_app_main() == 0);
    assert((profile_mode || quit_sent) && !key_waits && !loading_text && graphics_sessions == 1 && !graphics &&
           !buffers[1] && !buffers[2] && !buffers[3] && !buffers[4]);
    if (cancel_loading) {
        assert(releases == 2 && !presents && !audio_samples && !ended);
        puts("APP loading canceled with one Escape, progress text cleared");
        return 0;
    }
    unsigned expected_releases = reject_previous || reject_borrowed || reject_background ? 2u :
        reject_pair || split_background ? 4u : 3u;
#ifdef AW_TEXT_HASH
    if (reject_borrowed) ++expected_releases; /* Separate table buffer. */
#endif
    assert(presents >= 30 && audio_samples > 0 && releases == expected_releases && !unexpected_extra_acquisitions && ended);
    assert(saw_pair == !(reject_pair || reject_previous));
    if (split_background) assert(saw_head && saw_tail && !saw_background);
    if (reject_tail) assert(saw_head && !saw_tail && !saw_background);
    if (reject_background || reject_previous || reject_borrowed) assert(!saw_background && !saw_head && !saw_tail);
    assert(!legacy_page_begins);
    if(page_mode && page_mode!=4) {
        assert(page_begins==2 && page_selects && !paging);
        if(page_mode==1) assert(page_shows && !page_ends && !normal_started);
        else assert(page_ends==1 && normal_started && (page_mode!=3 || page_shows));
    } else if(page_mode==4) assert(!page_selects && !page_shows && !page_ends && normal_started);
    if(profile_mode) {
#if defined(AW_TEST_LCD_FULL_FAIL_SPI) || defined(AW_TEST_LCD_FULL_FAIL_FILE)
        assert(strstr(debug_output,"AWFULL FAIL"));
#elif defined(AW_TEST_LCD_FULL)
        assert(strstr(debug_output,"AWFULL PASS"));
#elif defined(AW_TEST_LCD_READBACK_FAIL)
        assert(strstr(debug_output,"AWPIX FAIL"));
#elif defined(AW_TRACE_HOST)
        assert(checked_frames == 67 && strstr(debug_output, "SCK END 0 0"));
#else
        assert(strstr(debug_output,"AWSTORM DONE"));
#endif
        fputs(debug_output,stdout);
    }
#if defined(AW_TEST_REAL_SESSION)
    assert(prepare_calls == 1 && close_calls == (retry_frames ? 2u : 1u));
    assert(!prepared && !reserved && (reject_reservation || arena_frame));
    aw_test_buffers_end();
#endif
    printf("APP host run%s%s%s%s%s%s: %u display strips, %u audio samples, clean shutdown\n",
           reject_previous ? " without previous frame" : "",
           reject_borrowed ? " without borrowed framebuffer" : "", reject_background ? " without background cache" : "",
           reject_pair ? " with separate frame buffers" : "", split_background ? " with split cache" : "",
           reject_tail ? " after split allocation failure" : "", presents, audio_samples);
    return 0;
}
