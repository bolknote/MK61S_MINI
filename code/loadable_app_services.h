#ifndef MK61_LOADABLE_APP_SERVICES_H
#define MK61_LOADABLE_APP_SERVICES_H

#include "loadable_app_api.h"
#include <stdbool.h>
#include <stdarg.h>

/* Public extended services, obtained through mk61_app_api.query_service.
 * Canonical System APP and ordinary APP use this exact same table. */
#define MK61_APP_SERVICES_MAGIC 0x31535953UL
#define MK61_APP_SERVICES_VERSION 2U
#define MK61_SERVICE_MAX_ROWS 10U
#define MK61_SERVICE_LEASE_BYTES 32U

#define MK61_APP_SERVICE_COMMON 1U

enum mk61_service_capability {
  MK61_SERVICE_CAP_UI = 1U << 0,
  MK61_SERVICE_CAP_FILES = 1U << 1,
  MK61_SERVICE_CAP_DIALOGS = 1U << 2,
  MK61_SERVICE_CAP_MEMORY = 1U << 3,
  MK61_SERVICE_CAP_EDITOR = 1U << 4,
  MK61_SERVICE_CAP_FONT = 1U << 5,
  MK61_SERVICE_CAP_REGISTERS = 1U << 6,
  MK61_SERVICE_CAP_MATH = 1U << 7,
  MK61_SERVICE_CAP_RUNTIME = 1U << 8,
  MK61_SERVICE_CAP_SETUP = 1U << 9,
  MK61_SERVICE_CAP_FORMAT = 1U << 10,
  MK61_SERVICE_CAP_UI_FONT = 1U << 11,
  MK61_SERVICE_CAP_NUMBER_IO = 1U << 12,
  MK61_SERVICE_CAP_TEXT_FONT = 1U << 13,
  MK61_SERVICE_CAP_FLOAT_CONVERT = 1U << 14,
  /* Storage primitives for canonical USBDISK.APP and SRCEDIT.APP. */
  MK61_SERVICE_CAP_USBDISK = 1U << 15,
  /* Directory traversal and handoff policy used by EXPLORER.APP. */
  MK61_SERVICE_CAP_EXPLORER = 1U << 16,
  MK61_SERVICE_CAP_APP_FLOW = 1U << 17,
  MK61_SERVICE_CAP_RESOURCES = 1U << 18,
  MK61_SERVICE_CAP_DEBUG_IO = 1U << 19,
  MK61_SERVICE_CAP_BASIC_GRAPHICS = 1U << 20,
  MK61_SERVICE_CAP_BUFFERS = 1U << 21,
  MK61_SERVICE_CAP_EXTERNAL_BUFFERS = 1U << 22,
  MK61_SERVICE_CAP_COLOR_DISPLAY = 1U << 23,
  MK61_SERVICE_CAP_FILE_BYTES = 1U << 24,
  MK61_SERVICE_CAP_TEXT_INPUT = 1U << 25,
  MK61_SERVICE_CAP_FILE_WRITE_SOURCE = 1U << 26,
  MK61_SERVICE_CAP_MENU_SOURCE = 1U << 28,
  MK61_SERVICE_CAP_NUMBER_FIXED = 1U << 29,
  MK61_SERVICE_CAP_TEXT_COLORS = 1U << 30,
  MK61_SERVICE_CAP_ECMA_NUMBERS = 1U << 31,
  MK61_SERVICE_CAP_AUDIO_STREAM = 1U << 27
};
enum mk61_service_memory_arena {
  MK61_SERVICE_WORKSPACE = 0, MK61_SERVICE_SCRATCH = 1
};
/* The owner argument of MEMORY_ACQUIRE/MEMORY_DATA is an mk61_app_kind.
 * Most ordinary APP pass mk61_app_current_kind; this alias is convenient for
 * APP that can only ever be launched as APPLICATION. */
#define MK61_SERVICE_OWNER_APP 4U

#define MK61_SERVICE_ROOT_ID 0xFFFFU
#define MK61_SERVICE_INVALID_ID 0xFFFFU
enum mk61_service_file_type {
  MK61_SERVICE_FILE_MK61 = 0, MK61_SERVICE_FILE_FOCAL = 2,
  MK61_SERVICE_FILE_BASIC = 3, MK61_SERVICE_FILE_TEXT = 4,
  MK61_SERVICE_FILE_STATE = 5, MK61_SERVICE_FILE_FONT = 6,
  MK61_SERVICE_FILE_WBMP = 7, MK61_SERVICE_FILE_APP = 8,
  MK61_SERVICE_FILE_CHIP8 = 9, MK61_SERVICE_FILE_MARKDOWN = 10,
  MK61_SERVICE_FILE_MK61_BINARY = 11, MK61_SERVICE_FILE_SHEET = 12,
  MK61_SERVICE_FILE_URQ = 13, MK61_SERVICE_FILE_URQ_DATA = 14,
  MK61_SERVICE_FILE_URQ_SAVE = 15,
  /* Physical binary media with a file association; not a C6/C9 type. */
  MK61_SERVICE_FILE_EXTERNAL_BINARY = 254
};
enum mk61_service_ref_kind {
  MK61_SERVICE_REF_X = 0, MK61_SERVICE_REF_Y, MK61_SERVICE_REF_Z,
  MK61_SERVICE_REF_T, MK61_SERVICE_REF_R
};

enum mk61_service_operation {
  MK61_SERVICE_DISPLAY = 1, MK61_SERVICE_KEYBOARD, MK61_SERVICE_SETTINGS,
  MK61_SERVICE_RANDOM, MK61_SERVICE_MICROS, MK61_SERVICE_FILE_COUNT,
  MK61_SERVICE_FILE_ENTRY, MK61_SERVICE_FILE_RESOLVE, MK61_SERVICE_FILE_WRITE,
  MK61_SERVICE_FILE_REMOVE, MK61_SERVICE_FILE_CHOOSE, MK61_SERVICE_FILE_SAVE_TARGET,
  MK61_SERVICE_MEMORY_ACQUIRE, MK61_SERVICE_MEMORY_RELEASE, MK61_SERVICE_MEMORY_DATA,
  MK61_SERVICE_TEXT_ROWS, MK61_SERVICE_EDITOR_DRAW, MK61_SERVICE_EDITOR_SCROLL,
  MK61_SERVICE_MENU, MK61_SERVICE_FONT, MK61_SERVICE_REF_READ, MK61_SERVICE_REF_WRITE,
  MK61_SERVICE_FILE_EXISTS, MK61_SERVICE_EDITOR_KEY, MK61_SERVICE_SETUP,
  MK61_SERVICE_CAPABILITIES,
  MK61_SERVICE_UI_FONT,
  MK61_SERVICE_NUMBER_FORMAT,
  MK61_SERVICE_NUMBER_PARSE,
  MK61_SERVICE_REF_PARSE,
  MK61_SERVICE_TEXT_FONT,
  MK61_SERVICE_FLOAT_CONVERT,
  MK61_SERVICE_USBDISK,
  /* Append-only Explorer primitives. FILE_ENTRY remains the common wire
   * representation; CHILD only changes how that entry is addressed. */
  MK61_SERVICE_FILE_CHILD_COUNT,
  MK61_SERVICE_FILE_CHILD,
  MK61_SERVICE_FILE_ACTIONS,
  MK61_SERVICE_RESOURCE_READ,
  /* Opt-in Serial diagnostic line: a=byte count (<=128), payload=bytes. */
  MK61_SERVICE_DEBUG_WRITE,
  /* Diagnostic only: a=opcode group (0..8), b=samples, c=integer pairs,
   * payload=uint64_t cycles. No Serial output while a Screen packet is live.
   * With RAW_OPCODE set, a's lower bits contain a wire opcode, or 256 for
   * a fused integer block; sampling ends before the service call.
   * Ordinary residents reject this optional operation without side effects. */
  MK61_SERVICE_VM_PROFILE,
  /* Synchronous basic_graphics::Request; c=sizeof(request), result=Result+1.
   * c=0,payload=NULL: a=control operation; dimensions/ACTIVE return their value. */
  MK61_SERVICE_BASIC_GRAPHICS,
  /* Synchronous native BASIC source processor with APP-local callbacks. */
  MK61_SERVICE_BASIC_FRONTEND,
  /* a=language_vm::Error, b=Russian flag; resident ROM text pointer, or 0. */
  MK61_SERVICE_LANGUAGE_ERROR_TEXT,
  /* Optional block buffers: a=mk61_buffer_operation, b=0,
   * c=sizeof(mk61_service_buffer), payload=request. Returns 1/0.
   * Existing pointer-based MEMORY operations retain their original ABI. */
  MK61_SERVICE_BUFFER,
  /* Optional paletted LCD presentation. a=mk61_color_operation, b=0,
   * c/payload depend on the color operation (below).
   * PRESENT copies the source before returning: 1=accepted, 2=busy,
   * 0=invalid/unsupported. END drains transfers and restores normal output.
   * The host also ends the session automatically on APP return. */
  MK61_SERVICE_COLOR_DISPLAY,
  /* Physical bytes, independent of file type and M8 text decoding.
   * a=mk61_file_bytes_operation, b=0, c=sizeof(mk61_service_file_bytes).
   * Paths are M8, relative to the running APP's directory, or absolute.
   * STAT/CHILD use data=mk61_service_file_info, size=sizeof(info).
   * READ copies exactly size bytes (<=4096), with a 32-bit file offset.
   * WRITE replaces an existing range (<=4096); it cannot extend/create a file.
   * CHILD uses offset as the zero-based directory index. Returns 1/0. */
  MK61_SERVICE_FILE_BYTES,
  MK61_SERVICE_TEXT_INPUT,
  MK61_SERVICE_FILE_WRITE_SOURCE,
  /* Mono signed 16-bit PCM. a=mk61_audio_operation,b=0,c=sizeof(request).
   * OPEN: rate=25000, volume=0..100. WRITE: samples/count in, accepted
   * count out (nonblocking, <=1024). STATUS returns queue/underrun counts.
   * CLOSE also accepts c=0,payload=NULL. APP return closes automatically. */
  MK61_SERVICE_AUDIO_STREAM,
  /* Optional compute-frequency hint. a=mk61_compute_operation,b=token,
   * c=0,payload=NULL. PROBE returns MK61_COMPUTE_MAGIC (old hosts return0).
   * BEGIN/END are nested LIFO leases owned by the current logical APP/flow;
   * all outstanding leases end automatically on return/error. MHz are chosen
   * by the resident's user setting, never supplied by the APP. */
  MK61_SERVICE_COMPUTE
};
enum mk61_compute_operation {
  MK61_COMPUTE_PROBE, MK61_COMPUTE_BEGIN, MK61_COMPUTE_END, MK61_COMPUTE_HZ
};
#define MK61_COMPUTE_MAGIC UINT32_C(0x434D5031)
enum mk61_audio_operation { MK61_AUDIO_OPEN, MK61_AUDIO_WRITE, MK61_AUDIO_STATUS, MK61_AUDIO_CLOSE,
  /* c=sizeof(mk61_service_audio_synth). Callback runs on core 1's timer IRQ;
   * it must not call resident services, allocate, block or use core-0 state
   * without synchronization. Returns signed L/R packed in low/high 16 bits.
   * CLOSE waits until no callback can execute before APP memory is freed. */
  MK61_AUDIO_SYNTH_OPEN,
  /* Optional AY/TurboSound coprocessor. c=sizeof(mk61_service_audio_psg).
   * Result: 2=M3,1=local synth at its normal clock,0=unsupported/invalid.
   * Pointers remain live until CLOSE; the resident stops consumers first.
   * Old residents reject this operation; callers may use SYNTH_OPEN. */
  MK61_AUDIO_PSG_OPEN,
  /* Same request as PSG_OPEN, but requires the remote synth. Unavailable
   * hardware returns0; a failed stream closes without local fallback or a
   * CPU clock change. Older hosts reject this optional operation. */
  MK61_AUDIO_PSG_ONLY_OPEN,
  /* Optional v2 request: c=sizeof(mk61_service_audio_psg_config).
   * Older residents reject it, allowing a correctly configured local synth. */
  MK61_AUDIO_PSG_CONFIG_OPEN, MK61_AUDIO_PSG_CONFIG_ONLY_OPEN,
  /* Optional PCM reservation: same request as OPEN, but no playback or IRQ.
   * OPEN consumes the reservation; CLOSE and APP return release it. Old
   * residents return 0 and callers can proceed directly to OPEN. */
  MK61_AUDIO_PREPARE,
  /* Optional 10-bit PWM output for a PCM16 stereo synth. Empty request
   * probes support. Otherwise use the SYNTH_OPEN request at 25 or 44.1 kHz.
   * A 44.1 kHz stream needs a DMA timer and returns 0 if unavailable. */
  MK61_AUDIO_SYNTH_HIRES_OPEN,
  /* Stop a local synth before changing its format. A subsequent SYNTH_OPEN
   * can reuse the audio clock. CLOSE and APP return release that clock. */
  MK61_AUDIO_SYNTH_RECONFIGURE
};
typedef struct mk61_service_audio_synth {
  uint32_t (*sample)(void*);
  void* context;
  uint32_t rate,volume;
} mk61_service_audio_synth;
typedef struct mk61_service_audio_psg {
  mk61_service_audio_synth local;
  const char* module_path; /* M8 path, relative to the APP; normally AY.S3M. */
  uint8_t* psg[2];        /* Pointer-free PSG bodies, exactly 132 bytes each. */
  uint32_t psg_bytes,extensions;
  /* SRAM ring records: LE uint32 time; uint8 device,reg,value,reserved.
   * device0/1=AY,2=beeper,3=Covox,4=SpecDrum. Timings use 140 cycles/sample.
   * Word cursors use acquire/release atomics; capacity is a power of two. */
  const uint8_t* events;
  uint32_t event_capacity;
  volatile uint32_t* read;
  const volatile uint32_t *write,*produced;
  volatile uint32_t* time;
  const volatile uint8_t* running;
  uint8_t* dac; /* Consecutive consumer-owned beeper/Covox/SpecDrum bytes. */
  int32_t *dc_input,*dc_output;
  /* Core0, after all remote consumers stop. Restore a local synth on loss;
   * context is local.context. Must not call resident services. */
  void (*recover)(void*);
} mk61_service_audio_psg;
enum mk61_psg_layout { MK61_PSG_MONO, MK61_PSG_ABC, MK61_PSG_ACB };
enum mk61_psg_chip { MK61_PSG_AY, MK61_PSG_YM };
typedef struct mk61_service_audio_psg_config {
  mk61_service_audio_psg psg;
  uint32_t layout,chip;
  /* Six consumer-owned signed words, live until CLOSE: chip0 L/R rate
   * converters, chip1 L/R, right DC input/output. Left DC uses psg's fields.
   * Local and remote consumers share/export these exact filter states. */
  int32_t* stereo;
} mk61_service_audio_psg_config;
typedef struct mk61_service_audio {
  const int16_t* samples;
  uint32_t count,rate,volume,queued,underruns;
} mk61_service_audio;
/* Optional APP-owned text session. BEGIN receives layout (0 EN,1 RU);
 * POLL consumes one original keyboard event as an M8 character or editing
 * command. END releases the session. c=sizeof(mk61_service_text_event),
 * except END also accepts c=0,payload=NULL. No duplicate keyboard queue. */
enum mk61_text_input_operation { MK61_TEXT_BEGIN, MK61_TEXT_POLL, MK61_TEXT_END };
enum mk61_text_input_kind {
  MK61_TEXT_NONE, MK61_TEXT_CHAR, MK61_TEXT_LEFT, MK61_TEXT_RIGHT,
  MK61_TEXT_BACKSPACE, MK61_TEXT_DELETE, MK61_TEXT_HOME, MK61_TEXT_END_LINE,
  MK61_TEXT_UP, MK61_TEXT_DOWN, MK61_TEXT_PAGE_UP, MK61_TEXT_PAGE_DOWN,
  MK61_TEXT_SUBMIT, MK61_TEXT_CANCEL, MK61_TEXT_MENU, MK61_TEXT_LAYOUT
};
typedef struct mk61_service_text_event {
  uint32_t kind, value, layout, reserved;
} mk61_service_text_event;
/* FILE_WRITE_SOURCE: a=parent,b=preferred,c=file type. The synchronous reader
 * can be called repeatedly/out of order and must return the exact immutable
 * range requested. No callback/address survives the call. Atomic publication
 * sets id only on success. Query CAP_FILE_WRITE_SOURCE before use. */
typedef struct mk61_service_write_source {
  const char* name;
  void* context;
  int (*read)(void*, uint32_t offset, uint8_t* output, uint32_t size);
  uint32_t size, id;
} mk61_service_write_source;
enum mk61_file_bytes_operation { MK61_FILE_BYTES_STAT, MK61_FILE_BYTES_READ, MK61_FILE_BYTES_CHILD,
  /* Bounded overwrite of an existing file, <=4096 bytes. Journaled on Pico;
   * never extends the file. Same request as READ; data is the source. */
  MK61_FILE_BYTES_WRITE,
  /* Resolve a physical file/directory ID to its absolute M8 path.
   * path=NULL,data=char[capacity],offset=id,size=capacity incl NUL.
   * Returns 1/0; on failure the output is unchanged. */
  MK61_FILE_BYTES_PATH,
  /* Atomically create a binary file from a synchronous write_source.
   * b=0, c=sizeof(mk61_service_write_source), name is an M8 path relative
   * to the APP or absolute. Existing files are rejected. No ID is assigned. */
  MK61_FILE_BYTES_WRITE_SOURCE,
  /* Resolve a physical APP-relative or absolute path to a file ID that can
   * be passed in an APP Flow context. data=NULL, offset=size=0. Returns
   * file ID + 1 or zero. Directory paths are rejected. */
  MK61_FILE_BYTES_ID,
  /* Optional read-only access to the exact filesystem names, including
   * characters outside M8. Query with b=c=0, payload=NULL. Otherwise b is
   * PATH, CHILD, STAT or READ, using the usual file_bytes request and
   * absolute UTF-8 paths. CHILD returns 1 for an entry, 2 at end, 0 on
   * error. Consecutive indices can share a directory cursor. */
  MK61_FILE_BYTES_NATIVE
};
typedef struct mk61_service_file_bytes {
  const char* path;
  void* data;
  uint32_t offset,size;
} mk61_service_file_bytes;
typedef struct mk61_service_file_info {
  uint32_t size,directory;
  char name[256];
} mk61_service_file_info;
enum mk61_color_operation { MK61_COLOR_AVAILABLE, MK61_COLOR_PRESENT, MK61_COLOR_END,
  /* c=128,payload=64 native RGB565 words. Copy while LCD idle; 1/2/0.
   * TILE8 uses this palette. The original frame descriptor is unchanged. */
  MK61_COLOR_PALETTE64,
  /* Optional LCD SPI clock: b=0,c=4,payload=uint32_t requested Hz.
   * Pico accepts 12000000,24000000 or 0 (firmware default). Returns actual
   * Hz after draining the LCD, or 0 if unsupported/invalid. END and APP
   * return restore the firmware default, including before the first frame.
   * Older hosts return 0; the APP may keep their original clock. */
  MK61_COLOR_SPI_HZ,
  /* Optional strip-renderer transaction. BEGIN: b=0,c=sizeof(scroll),payload
   * points to absolute GRAM mapping. Returns 1 if the previous image can be
   * reused, 3 if the caller must repaint the whole surface, 2 busy, 0 unsupported
   * or invalid. Offset and previous are relative to top; both are <height.
   * PRESENT keeps logical screen coordinates and copies its source as usual.
   * END: b=c=0,payload=NULL. Publishes the new scan origin after all strips;
   * returns 1 accepted, 2 busy, or 0 after a failed strip. After that 0 the
   * transaction stays open: repaint every pixel, then retry END. COLOR_END
   * cancels an unfinished transaction. Old hosts return 0 for BEGIN, so callers
   * retain ordinary full redraws. No frame descriptor or snapshot size changes. */
  MK61_COLOR_SCROLL_BEGIN, MK61_COLOR_SCROLL_END,
  /* Returns a bit for each supported mk61_color_format. */
  MK61_COLOR_FORMATS,
  /* Optional whole-panel inversion relative to the normal display mode.
   * b=0,c=4,payload=uint32_t (0 normal, 1 inverted). Returns 1 applied,
   * 2 while a frame is in flight, or 0 if unsupported/invalid. The whole
   * physical screen, including margins, is affected; pixel memory is not.
   * Restore normal before PRESENT. COLOR_END and APP return also restore it. */
  MK61_COLOR_INVERT,
  /* Optional two-page LCD transaction. BEGIN_V2 takes mk61_service_color_pages;
   * SELECT and SHOW take a uint32_t page (0 or 1). PRESENT writes into the
   * selected page using screen coordinates, INDEX4 and ordinary RGB565 colors.
   * It must preserve pixels outside the supplied rectangle and stay inside
   * the configured vertical area. The panel handles black margins internally.
   * SHOW waits for writes and publishes a completed page. END restores the
   * ordinary display mapping; COLOR_END and APP return also restore it. Use
   * the ordinary draw path if BEGIN_V2 is unsupported. BEGIN is the retired
   * experimental operation and its slot is reserved for ABI compatibility.
   * Return values: 1 accepted, 2 busy, 0 unsupported/invalid/failed. */
  MK61_COLOR_PAGES_BEGIN, MK61_COLOR_PAGE_SELECT, MK61_COLOR_PAGE_SHOW, MK61_COLOR_PAGES_END,
  MK61_COLOR_PAGES_BEGIN_V2,
  /* Experimental. Both take a logical page index (u32). SPARE selects the
   * non-displayed rows. It returns 3 for the leading part of the future
   * image or 4 for the trailing part. REBASE requires a hidden target and
   * a fully initialized spare area. Supply complete rows in ascending
   * order; regular SELECT exits the spare write selection. */
  MK61_COLOR_PAGE_SPARE, MK61_COLOR_PAGE_REBASE,
  /* Optional foreground scratch, revocable when the shell or USB needs its
   * raster. b=0, c=sizeof(mk61_service_color_scratch). BEGIN takes size
   * and returns a nonzero token. WRITE initializes a contiguous prefix
   * (overwrites within it are allowed). READ copies initialized bytes.
   * RELEASE takes the token. Copies and RELEASE return 1 or 0. An old
   * token fails after revocation or COLOR_END. No address escapes the host. */
  MK61_COLOR_SCRATCH_BEGIN, MK61_COLOR_SCRATCH_WRITE, MK61_COLOR_SCRATCH_READ,
  MK61_COLOR_SCRATCH_RELEASE
};
typedef struct mk61_service_color_scratch {
  uint32_t token, offset, size;
  uint8_t *data;
} mk61_service_color_scratch;
typedef struct mk61_service_color_scroll {
  uint16_t top, height, previous, offset;
} mk61_service_color_scroll;
typedef struct mk61_service_color_pages {
  uint16_t top, height; /* Full width, 2*height <= the controller's GRAM rows. */
} mk61_service_color_pages;
enum mk61_color_format {
  /* Horizontal, high nibble first; each row occupies ceil(width/2) bytes. */
  MK61_COLOR_INDEX4,
  /* Horizontal MSB-first bits plus one byte per 8x8 tile: high nibble is
   * the zero-bit color, low nibble the one-bit color. Dimensions are /8. */
  MK61_COLOR_TILE1,
  /* Same bitmap; two bytes per 8x8 tile: zero-bit index, one-bit index.
   * Indices are 0..63 in the separately copied 64-color palette. */
  MK61_COLOR_TILE8,
  /* MSB-first bitmap, with two little-endian RGB565 colors (paper, ink)
   * per group of 8 pixels on every scanline. Width must be divisible by 8. */
  MK61_COLOR_CELL565,
  /* Tightly packed little-endian RGB565 rows; no tiles or palette. */
  MK61_COLOR_RGB565
};
#define MK61_COLOR_SNAPSHOT_BYTES 12800U
/* With CAP_TEXT_COLORS, rectangle updates can retain pixels outside the
 * rectangle. Other frames retain the original background-fill behavior. */
#define MK61_COLOR_PRESERVE_OUTSIDE 0x8000U
typedef struct mk61_service_color_frame {
  const uint8_t* pixels;
  const uint8_t* tiles;
  uint32_t pixel_bytes, tile_bytes;
  uint16_t palette[16]; /* Native RGB565 words. */
  uint16_t x, y, width, height;
  uint16_t background; /* Fill outside the image when geometry/color changes. */
  uint16_t format;
} mk61_service_color_frame;
enum mk61_buffer_operation {
  MK61_BUFFER_ACQUIRE, MK61_BUFFER_RELEASE, MK61_BUFFER_INFO,
  MK61_BUFFER_READ, MK61_BUFFER_WRITE, MK61_BUFFER_FILL,
  MK61_BUFFER_WINDOW_OPEN, MK61_BUFFER_WINDOW_COMMIT, MK61_BUFFER_WINDOW_CLOSE,
  MK61_BUFFER_PRESENT,
  /* Optional per-invocation SRAM arena. RESERVE takes size and succeeds only
   * before any direct buffer is acquired; UNRESERVE needs no live slices.
   * Later DIRECT acquisitions use it when a contiguous slice fits and retain
   * the ordinary heap fallback. All reservations expire on APP return. Older
   * ABI 6 residents return 0; callers can use ordinary buffer acquisition. */
  MK61_BUFFER_RESERVE, MK61_BUFFER_UNRESERVE
};
enum mk61_buffer_access { MK61_BUFFER_DIRECT, MK61_BUFFER_BLOCK, MK61_BUFFER_EXTERNAL };
enum mk61_buffer_storage { MK61_BUFFER_NONE, MK61_BUFFER_SRAM, MK61_BUFFER_PSRAM };
#define MK61_BUFFER_WINDOW_WRITABLE 1U
#define MK61_BUFFER_IO_BYTES 4096U
/* ACQUIRE: size/access in; handle/storage out. Allocated bytes are uninitialized.
 * INFO: handle in; size/storage/data out (data is NULL for PSRAM).
 * READ/WRITE/FILL: handle/offset/size in, at most IO_BYTES. data is the SRAM
 * source/target; FILL uses flags as a byte value. No implicit UI service.
 * WINDOW_OPEN: handle/offset/size/flags in; window/data out. The parent is
 * pinned. COMMIT/CLOSE identify window; CLOSE discards uncommitted edits.
 * PRESENT: handle/offset/size identifies a native monochrome frame; graphics
 * must be active. The host stages it in its existing display buffer.
 * All handles/pointers/windows expire on APP return and cannot be reused by
 * a subsequent invocation. RELEASE refuses a live window. Callers must query
 * CAP_BUFFERS; CAP_EXTERNAL_BUFFERS additionally promises an external backend. */
typedef struct mk61_service_buffer {
  uint32_t handle, offset, size;
  uint8_t* data;
  uint32_t access, storage, window, flags;
} mk61_service_buffer;
#define MK61_VM_PROFILE_RAW_OPCODE UINT32_C(0x80000000)
/* RAW_OPCODE only: payload low word = elapsed cycles, high word = calibrated
 * read overhead. b>1 identifies one fused integer block, not a scalar batch.
 * Resident subtracts/clamps, keeping the diagnostic APP small. */
#define MK61_VM_PROFILE_CYCLE_PAIR UINT32_C(0x40000000)

/* Immutable resource spans. Operation 0 returns the current media revision;
 * operation 1 reads exactly length bytes only while that revision matches.
 * A suspended APP can pass this data again after relocation.
 * Operation 4 returns the catalog revision (staging writes do not change it).
 * Operation 5 reads without materializing the whole file in the read cache;
 * reserved=0 checks media revision, reserved=1 checks catalog revision,
 * reserved=2 checks the per-file content stamp. Operation 6 stores that
 * stamp in the uint32_t payload for inode b, independent of unrelated writes. */
typedef struct mk61_service_resource {
  uint32_t revision;
  uint16_t id, offset;
  uint8_t* output;
  uint16_t length, reserved;
} mk61_service_resource;
/* Operation 2 streams a bounded source-span recipe through a synchronous
 * consumer. Neither the callback nor APP addresses survive this call. */
typedef struct mk61_service_resource_stream {
  uint32_t revision;
  uint16_t id, source_size;
  const uint8_t* recipe;
  uint16_t recipe_size, reserved;
  void* context;
  bool (*append)(void*, const char*, uint16_t, bool first);
} mk61_service_resource_stream;
/* Operation 3 synchronously streams unmodified binary file bytes once. With
 * NULL payload it returns 1 when supported; older ABI 6 residents return 0.
 * UI-enabled SETUP.APP requires this probe at initialization.
 * File CRC and the media revision must still match after the final callback. */
typedef struct mk61_service_resource_bytes {
  uint32_t revision;
  uint16_t id, source_size;
  void* context;
  bool (*next)(void*, uint8_t);
} mk61_service_resource_bytes;

/* Narrow resident C6 backend for USBDISK.APP. FAT, LFN, conversion and commit
 * policy remain in the APP; these operations only expose atomic store facts
 * and mutations which cannot be implemented outside the resident driver. */
enum mk61_service_usbdisk_operation {
  MK61_USBDISK_READY,
  MK61_USBDISK_GEOMETRY,
  MK61_USBDISK_MAX_NODES,
  MK61_USBDISK_CHILD_COUNT,
  MK61_USBDISK_CHILD,
  MK61_USBDISK_CREATE_DIRECTORY,
  MK61_USBDISK_MOVE_RENAME,
  MK61_USBDISK_ALLOCATE_DIRECTORY_EXTENT,
  MK61_USBDISK_RELEASE_DIRECTORY_EXTENT,
  MK61_USBDISK_FIRST_DIRECTORY_EXTENT,
  MK61_USBDISK_NEXT_DIRECTORY_EXTENT,
  MK61_USBDISK_DIRECTORY_EXTENT_INFO,
  MK61_USBDISK_FIRST_FILE_EXTENT,
  MK61_USBDISK_NEXT_FILE_EXTENT,
  MK61_USBDISK_FILE_EXTENT_INFO,
  MK61_USBDISK_RELEASE_FILE_EXTENT,
  MK61_USBDISK_STAGE_WRITE,
  MK61_USBDISK_STAGE_READ,
  MK61_USBDISK_STAGE_EXISTS,
  MK61_USBDISK_STAGE_COUNT,
  MK61_USBDISK_STAGE_DISCARD_ALL,
  MK61_USBDISK_STAGE_CLEAR,
  MK61_USBDISK_STAGE_LOCK,
  MK61_USBDISK_STAGE_NARROW_MATCHING,
  MK61_USBDISK_STAGE_RESTORE_FULL,
  MK61_USBDISK_STAGE_UNLOCK,
  MK61_USBDISK_WRITE_FILE_SOURCE,
  MK61_USBDISK_VALIDATE_APP,
  MK61_USBDISK_MAX_FILE_SIZE,
  MK61_USBDISK_VOLUME_SERIAL,
  MK61_USBDISK_MEDIA_REVISION,
  /* Diagnostic breadcrumb emitted by USBDISK.APP during MSC startup. */
  MK61_USBDISK_STARTUP_STAGE,
  /* One bounded copy replaces hundreds of per-sector presence queries. */
  MK61_USBDISK_STAGE_SNAPSHOT,
  /* Perform one bounded, power-safe directory-tail trim transaction. */
  MK61_USBDISK_TRIM_DIRECTORY_EXTENTS,
  /* Drop AppleDouble data from the journal as soon as its name is known. */
  MK61_USBDISK_STAGE_FORGET,
  /* One CRC-checked decode, instead of restarting it for each range. */
  MK61_USBDISK_STREAM_FILE,
  MK61_USBDISK_EXPORTED_SIZE,
  /* Append-only, negotiated C9 private operations. Common ABI stays v2. */
  MK61_USBDISK_C9_READY,
  MK61_USBDISK_FAT_FIRST_CLUSTER,
  MK61_USBDISK_FAT_CHAIN_COUNT,
  MK61_USBDISK_FAT_CHAIN_CLUSTER,
  MK61_USBDISK_FAT_CLUSTER_INFO,
  MK61_USBDISK_FAT_PROJECTION_BEGIN,
  MK61_USBDISK_IMPORT_PLAN_BEGIN,
  MK61_USBDISK_IMPORT_PLAN_PUT,
  MK61_USBDISK_IMPORT_PLAN_GET,
  MK61_USBDISK_PREPARE_IMPORT_MAPPING,
  MK61_USBDISK_IMPORT_PLAN_END,
  MK61_USBDISK_CREATE_DIRECTORY_FROM_FAT,
  MK61_USBDISK_SET_DIRECTORY_CHAIN,
  MK61_USBDISK_ENSURE_DIRECTORY_CHAIN,
  MK61_USBDISK_C9_WRITE_FILE_SOURCE,
  MK61_USBDISK_NODE_AVAILABLE,
  MK61_USBDISK_STAGE_DISCARD_UNMATCHED,
  MK61_USBDISK_FAT_FIND_CHILD,
  MK61_USBDISK_IMPORT_NAME_GET,
  MK61_USBDISK_IMPORT_NAME_PUT,
  MK61_USBDISK_CATALOG_REVISION
};
typedef struct mk61_service_usbdisk_sink {
  void* context;
  int (*next)(void* context, uint8_t value);
} mk61_service_usbdisk_sink;
enum mk61_service_usbdisk_trim_result {
  MK61_USBDISK_TRIM_FAILED = 0,
  MK61_USBDISK_TRIM_COMPLETE = 1,
  MK61_USBDISK_TRIM_MORE = 2
};
typedef struct mk61_service_usbdisk_geometry {
  uint32_t capacity_bytes, physical_sectors;
  uint32_t locator_a_sector, locator_b_sector;
  uint32_t catalog_a_sector, catalog_b_sector;
  uint16_t catalog_table_sectors, catalog_bank_sectors;
  uint32_t data_first_sector, data_sector_count, stage_first_sector;
  uint16_t stage_sector_count;
  uint32_t settings_sector;
  uint16_t max_nodes;
  uint8_t sectors_per_cluster;
  uint16_t fat_sectors, root_entries, root_sectors;
  uint32_t logical_sectors;
} mk61_service_usbdisk_geometry;
typedef struct mk61_service_usbdisk_name {
  uint32_t id, parent, preferred, out_id;
  const char* name;
} mk61_service_usbdisk_name;
typedef struct mk61_service_usbdisk_extent {
  uint32_t id, owner, next, cluster_index;
} mk61_service_usbdisk_extent;
typedef int (*mk61_service_usbdisk_reader)(void* context, uint32_t offset,
                                          uint8_t* output, uint32_t size);
typedef int (*mk61_service_usbdisk_key_filter)(void* context, uint32_t key);
typedef struct mk61_service_usbdisk_source {
  uint32_t parent, preferred, type, size, out_id, extent_count;
  const char* name;
  void* context;
  mk61_service_usbdisk_reader read;
  const uint16_t* extents;
  uint8_t* compression_buffer;
  uint32_t compression_buffer_size;
  const uint8_t* contiguous_data;
} mk61_service_usbdisk_source;
typedef struct mk61_service_usbdisk_stage_filter {
  void* context;
  mk61_service_usbdisk_key_filter include;
  uint32_t* index_storage;
  uint32_t index_capacity;
} mk61_service_usbdisk_stage_filter;
typedef struct mk61_service_usbdisk_stage_snapshot {
  uint32_t* keys;
  uint32_t capacity;
  uint32_t count;
} mk61_service_usbdisk_stage_snapshot;
typedef struct mk61_service_usbdisk_app_validation {
  void* context;
  mk61_service_usbdisk_reader read;
  uint32_t size, status;
} mk61_service_usbdisk_app_validation;
enum mk61_service_float_convert_operation {
  MK61_FLOAT_FROM_DOUBLE,
  MK61_DOUBLE_FROM_FLOAT
};
typedef struct mk61_service_float_convert {
  double value;
  uint32_t bits;
} mk61_service_float_convert;
enum mk61_service_display_operation {
  MK61_SERVICE_DISPLAY_CLEAR, MK61_SERVICE_DISPLAY_CURSOR, MK61_SERVICE_DISPLAY_WRITE,
  MK61_SERVICE_DISPLAY_PRINT, MK61_SERVICE_DISPLAY_CURSOR_ON,
  MK61_SERVICE_DISPLAY_CURSOR_OFF, MK61_SERVICE_DISPLAY_SUPPORTS_CURSOR,
  MK61_SERVICE_DISPLAY_FLUSH, MK61_SERVICE_DISPLAY_BEGIN_UPDATE,
  MK61_SERVICE_DISPLAY_END_UPDATE, MK61_SERVICE_DISPLAY_END_VIEWPORT,
  MK61_SERVICE_DISPLAY_GRAPHICS, MK61_SERVICE_DISPLAY_WIDTH, MK61_SERVICE_DISPLAY_HEIGHT,
  MK61_SERVICE_DISPLAY_GRAPHICS_MODE,
  // Explicitly select the established cell renderer before language output.
  // Old residents safely ignore this append-only operation (they have no UI role).
  MK61_SERVICE_DISPLAY_END_UI_TEXT,
  // Draw one explicit glyph codepoint. Text itself is always passed as M8.
  MK61_SERVICE_DISPLAY_WRITE_CODEPOINT,
  // Resident-owned M8 word flow. Languages hand the complete logical line
  // to the display owner instead of copying font metrics and wrap policy.
  MK61_SERVICE_DISPLAY_FLOW_TEXT,
  // Proportional menu surface. Character displays accept BEGIN as a no-op;
  // EXPLORER.APP can therefore keep one UI implementation for every panel.
  MK61_SERVICE_DISPLAY_BEGIN_UI_TEXT,
  MK61_SERVICE_DISPLAY_UI_TEXT_ACTIVE,
  MK61_SERVICE_DISPLAY_UI_LINE,
  MK61_SERVICE_DISPLAY_MEASURE_UI_TEXT,
  MK61_SERVICE_DISPLAY_UI_TEXT_WIDTH,
  MK61_SERVICE_DISPLAY_BLINK_ON,
  /* Optional borrowed page-major bitmap, valid only until GRAPHICS_END.
   * b=sizeof(mk61_service_framebuffer), payload=output; unsupported returns 0. */
  MK61_SERVICE_DISPLAY_FRAMEBUFFER,
  /* Optional RGB565 UI row colors: b=foreground, c=background, payload=NULL.
   * Applies to subsequent UI_LINE/WRITE calls. Query CAP_TEXT_COLORS. */
  MK61_SERVICE_DISPLAY_UI_COLORS,
  /* Optional per-character RGB565 colors for an existing UI row.
   * b=row, c=count (<=64), payload=uint16_t[count], copied synchronously. */
  MK61_SERVICE_DISPLAY_UI_RUN_COLORS,
  /* Optional theme for the next native monochrome bitmap presentation.
   * b=sizeof(mk61_service_frame_theme), c=0, payload=request. Returns 0 on
   * older residents, allowing an APP to keep its original monochrome UI. */
  MK61_SERVICE_DISPLAY_FRAME_THEME
};
enum mk61_service_frame_ink {
  MK61_FRAME_MONO, MK61_FRAME_WHITE, MK61_FRAME_SOFT,
  MK61_FRAME_LINE, MK61_FRAME_OCHRE, MK61_FRAME_GREEN, MK61_FRAME_GRID,
  MK61_FRAME_STRIPES, MK61_FRAME_SELECTION
};
#define MK61_FRAME_THEME_COMMANDS 7U
typedef struct mk61_service_frame_ink_rect {
  uint16_t x,y,width,height;
  uint16_t column_width,row_pitch; /* Grid spacing or stripe height (row_pitch). */
  uint8_t ink;
} mk61_service_frame_ink_rect;
typedef struct mk61_service_frame_theme {
  uint8_t base,count;
  mk61_service_frame_ink_rect rects[MK61_FRAME_THEME_COMMANDS];
} mk61_service_frame_theme;
typedef struct mk61_service_framebuffer {
  uint8_t* pixels;
  uint32_t bytes;
  uint16_t width,height;
} mk61_service_framebuffer;
enum mk61_service_text_flow_flag {
  MK61_SERVICE_TEXT_FLOW_TAIL = 1U,
  MK61_SERVICE_TEXT_FLOW_EMPTY_LINE = 2U
};
typedef struct mk61_service_text_flow {
  const char* text;
  uint32_t length, first_row, max_rows, flags;
} mk61_service_text_flow;
enum mk61_service_keyboard_operation {
  MK61_SERVICE_KEY_POLL, MK61_SERVICE_KEY_GET, MK61_SERVICE_KEY_WAIT,
  MK61_SERVICE_KEY_PRESSED, MK61_SERVICE_KEY_IMMEDIATE, MK61_SERVICE_KEY_CLEAR_IMMEDIATE,
  MK61_SERVICE_KEY_SCAN, MK61_SERVICE_KEY_HANDOFF, MK61_SERVICE_KEY_HANDOFF_PENDING,
  MK61_SERVICE_KEY_ANY, MK61_SERVICE_KEY_CLEAR_HOLD, MK61_SERVICE_KEY_LAST,
  /* Snapshot of physical/QWERTY wire keys, without consuming the event
   * queue. b=32, payload=256-bit map, bit N means wire code N is down.
   * Returns 1 if supported, 0 otherwise. Also includes USB/serial pulses. */
  MK61_SERVICE_KEY_BITMAP
};
enum mk61_service_setting { MK61_SERVICE_LANGUAGE, MK61_SERVICE_VOLUME,
                           MK61_SERVICE_ANGLE, MK61_SERVICE_REGISTER_F };
enum mk61_service_math_operation { MK61_SERVICE_SIN, MK61_SERVICE_COS, MK61_SERVICE_TAN,
  MK61_SERVICE_ASIN, MK61_SERVICE_ACOS, MK61_SERVICE_ATAN, MK61_SERVICE_LN, MK61_SERVICE_LOG10,
  MK61_SERVICE_EXP, MK61_SERVICE_SQRT, MK61_SERVICE_POW };

/* Temporary external text-font session, append-only operation 31.
 * BEGIN snapshots the resident display font. LOAD receives a zero-terminated
 * Fonts/<name>.FMK stem; resident M61 orchestration asks SETUP to compile
 * it, then replaces the text face atomically. RESTORE returns to the snapshot
 * while keeping the session open; END restores it and closes the session.
 * ACTIVATE re-enters the already loaded runtime face after a language selected
 * its ordinary renderer. A running APP must only use ACTIVATE: on F401 it
 * cannot load SETUP.APP into the APP arena that it already occupies. Signed results are
 * transported in call()'s u32. */
enum mk61_service_text_font_operation {
  MK61_TEXT_FONT_BEGIN,
  MK61_TEXT_FONT_LOAD,
  MK61_TEXT_FONT_RESTORE,
  MK61_TEXT_FONT_END,
  MK61_TEXT_FONT_ACTIVATE
};
enum mk61_service_text_font_result {
  MK61_TEXT_FONT_NOT_FOUND = 0,
  MK61_TEXT_FONT_OK = 1,
  MK61_TEXT_FONT_INVALID = -1,
  MK61_TEXT_FONT_UNSUPPORTED = -2,
  MK61_TEXT_FONT_UNAVAILABLE = -3
};

/* SETUP service v2. Explicit C fields, no native C++ layouts. Version 2
 * makes FMK compilation an explicit SETUP -> resident transaction. */
enum { MK61_SETUP_API_VERSION = 2 };
enum mk61_setup_operation {
  MK61_SETUP_VERSION, MK61_SETUP_HARDWARE, MK61_SETUP_RTC_READ,
  MK61_SETUP_RTC_WRITE, MK61_SETUP_RTC_CALIBRATION, MK61_SETUP_FONT_READ,
  MK61_SETUP_FONT_APPLY, MK61_SETUP_FONT_PREVIEW, MK61_SETUP_FONT_PREVIEW_END,
  MK61_SETUP_LCD_CHAR, MK61_SETUP_FONT_RESTORE, MK61_SETUP_TEXT,
  MK61_SETUP_PHASE, MK61_SETUP_FEATURES,
  MK61_SETUP_UI_FONT_READ, MK61_SETUP_UI_FONT_APPLY,
  MK61_SETUP_TEXT_MODE,
  MK61_SETUP_UI_FONT_COUNT, MK61_SETUP_UI_FONT_ITEM,
  MK61_SETUP_UI_FONT_CURRENT, MK61_SETUP_UI_FONT_APPLY_ITEM,
  MK61_SETUP_UI_FONT_STEP,
  /* SETUP -> resident handoff for a fully compiled RAM font. */
  MK61_SETUP_PREPARED_FONT_INSTALL,
  /* Resolve a catalog key without recursively invoking SETUP. */
  MK61_SETUP_UI_FONT_SOURCE,
  /* Independent calculator face selection; gated by CALCULATOR_FONT. */
  MK61_SETUP_CALCULATOR_FONT_READ, MK61_SETUP_CALCULATOR_FONT_APPLY,
  /* b=0: local seconds since midnight; b=1: civil days since 1970-01-01.
   * c=0,payload=NULL. Query SETUP_FEATURE_RTC_VALUE before use. */
  MK61_SETUP_RTC_VALUE,
  /* a=0: profile | active<<8 | platform<<16 | count<<24 (0=unsupported).
   * a=1,b=profile: save requested profile, applied on next boot. */
  MK61_SETUP_COMPUTE_CLOCK,
  MK61_SETUP_SETTINGS_READ, /* payload=mk61_setup_settings */
  MK61_SETUP_SETTING_WRITE /* a=mk61_setting,b=value */
};
enum mk61_setting {
  MK61_SETTING_VOLUME, MK61_SETTING_IDLE_SIGNAL, MK61_SETTING_SPEED,
  MK61_SETTING_MEMORY, MK61_SETTING_RANDOM, MK61_SETTING_LANGUAGE,
  MK61_SETTING_OLED, MK61_SETTING_COUNT
};
enum mk61_settings_feature {
  MK61_SETTINGS_RTC=1, MK61_SETTINGS_FONTS=2,
  MK61_SETTINGS_OLED=4, MK61_SETTINGS_COMPUTE=8
};
typedef struct mk61_setup_settings {
  uint8_t value[MK61_SETTING_COUNT];
  uint8_t features;
} mk61_setup_settings;
enum mk61_setup_feature {
  MK61_SETUP_FEATURE_TEXT_PROFILE = 1u << 0,
  MK61_SETUP_FEATURE_EXTENDED_TEXT_PROFILE = 1u << 1,
  MK61_SETUP_FEATURE_UI_FONT = 1u << 2,
  MK61_SETUP_FEATURE_UI_TEXT_MODE = 1u << 3,
  MK61_SETUP_FEATURE_FIXED_CALCULATOR_FACE = 1u << 4,
  MK61_SETUP_FEATURE_UI_FONT_CATALOG = 1u << 5,
  MK61_SETUP_FEATURE_CLASSIC_UI_FONT = 1u << 6,
  MK61_SETUP_FEATURE_COMPACT_UI_FONT = 1u << 7,
  MK61_SETUP_FEATURE_CALCULATOR_FONT = 1u << 8,
  MK61_SETUP_FEATURE_RTC_VALUE = 1u << 9
};
enum mk61_calculator_font {
  MK61_CALCULATOR_FONT_MK61 = 0,
  MK61_CALCULATOR_FONT_CLASSIC_10X16 = 1
};
typedef struct mk61_setup_datetime {
  uint32_t year, month, day, hour, minute, second;
} mk61_setup_datetime;
typedef struct mk61_setup_hardware {
  uint32_t idcode, flash_kb, pin_code, valid, vdda, vbat;
  int32_t temperature;
  uint32_t battery_presence, battery_reason;
  char rtc_source[4], display[16];
} mk61_setup_hardware;
typedef struct mk61_setup_profile { uint8_t rows, width, height, gap; } mk61_setup_profile;
typedef struct mk61_setup_ui_font { uint8_t family, size; } mk61_setup_ui_font;
typedef struct mk61_setup_ui_font_item {
  uint32_t key;
  uint8_t size, reserved[3];
  char name[32];
} mk61_setup_ui_font_item;
enum mk61_setup_prepared_font_role {
  MK61_PREPARED_FONT_TEXT = 0,
  MK61_PREPARED_FONT_UI = 1
};
enum mk61_setup_prepared_font_flag {
  MK61_PREPARED_FONT_PERSIST = 1u << 0,
  MK61_PREPARED_FONT_SELECT_UI = 1u << 1
};
typedef struct mk61_setup_prepared_font {
  const uint8_t* data;
  uint32_t size, source_id, ui_key;
  uint8_t role, expected_height, flags, reserved;
} mk61_setup_prepared_font;
typedef struct mk61_setup_ui_font_source {
  uint32_t id;
  uint8_t size, reserved[3];
} mk61_setup_ui_font_source;

typedef struct mk61_service_file {
  uint32_t id, parent, size, type, kind;
  char name[32];
} mk61_service_file;
typedef struct mk61_service_write {
  const char* name;
  const uint8_t* data;
  uint32_t size, id;
} mk61_service_write;
typedef struct mk61_service_choice {
  mk61_service_file file;
  uint32_t parent;
} mk61_service_choice;
typedef struct mk61_service_save_target {
  char* name;
  uint32_t parent;
} mk61_service_save_target;
typedef struct mk61_service_lease {
  /* Opaque resident-owned storage, aligned for any supported native lease. */
  uint64_t opaque[MK61_SERVICE_LEASE_BYTES / 8];
  uint8_t* data;
  uint32_t size, fresh, image_crc;
} mk61_service_lease;
typedef struct mk61_service_editor {
  const char* source;
  uint32_t length, cursor, top, sms;
} mk61_service_editor;
typedef struct mk61_service_number_format {
  double value;
  char* output;
  uint32_t capacity, significant_digits;
} mk61_service_number_format;
/* NUMBER_FORMAT a=0: significant digits (existing contract).
 * a=1 with CAP_NUMBER_FIXED: decimal places, retaining trailing zeroes. */
enum mk61_number_format_operation { MK61_NUMBER_GENERAL, MK61_NUMBER_FIXED, MK61_NUMBER_FRACTIONAL,
  MK61_NUMBER_ECMA_GENERAL, MK61_NUMBER_ECMA_FRACTIONAL };
/* NUMBER_PARSE a=1 with CAP_ECMA_NUMBERS: whole-string numeric conversion.
 * NUMBER_FORMAT ECMA_FRACTIONAL: integers use shortest form, fractions have
 * exactly two decimal places, matching URQL substitutions. */
typedef struct mk61_service_number_parse {
  double value;
  const char* input;
  uint32_t consumed;
} mk61_service_number_parse;
typedef struct mk61_service_ref_parse {
  char name[4];
  uint32_t kind, reg;
} mk61_service_ref_parse;
typedef struct mk61_service_menu_item {
  const char* text;
  bool (*action)(void);
  uint32_t display_size;
} mk61_service_menu_item;
/* Optional bounded, synchronous scrolling menu. MENU: a=b=0,
 * c=sizeof(request), payload=request. label writes a NUL-terminated M8 row.
 * Returns 1 on confirmation, selected out; 0 on cancel/error. Callbacks
 * remain valid only until the service returns. Existing c=0 menus retain
 * their original contract. Query CAP_MENU_SOURCE before calling. */
typedef struct mk61_service_menu_source {
  const char* title;
  void* context;
  uint32_t count, selected;
  int (*label)(void*, uint32_t index, char*, uint32_t capacity);
} mk61_service_menu_source;
typedef struct mk61_service_glyph {
  uint32_t width, height;
  uint8_t pixels[8]; /* canonical row-major MSB, at most 8x8 */
} mk61_service_glyph;

/* Optional UC1609 font service, append-only operation 27. Query capability
 * before use: old hosts return no capability and retain the monospaced UI.
 * call(UI_FONT, INFO/GLYPH, codepoint, sizeof(payload), &payload).
 * INFO returns 1 even when family=0 (disabled). GLYPH takes family/size as
 * inputs so one document keeps consistent metrics if settings change later.
 * Families: 1=resident Pixel, 2=legacy Pixel alias, 3=active external FMK,
 * 4=resident Classic 10x16 (the built-in 5x8 bitmap scaled exactly 2x),
 * 5=resident Compact 3x5.
 * All outputs contain values/bytes only, never resident Flash pointers. */
enum mk61_service_ui_font_operation { MK61_UI_FONT_INFO, MK61_UI_FONT_GLYPH };
typedef struct mk61_service_ui_font_info {
  /* height is the real line envelope; zero from an older resident means size. */
  uint8_t family, size, ascent, descent, line_gap, height;
} mk61_service_ui_font_info;
typedef struct mk61_service_ui_glyph {
  uint8_t family, size, width, height, bearing_x;
  int8_t bearing_y;
  uint8_t advance, fallback;
  uint8_t pixels[32]; /* row-major MSB, ceil(width/8) bytes/row, at most 16x16 */
} mk61_service_ui_glyph;

typedef struct mk61_service_edit_hook {
  char* source;
  uint32_t length, cursor, capacity, shift;
  int32_t key, delta;
  void* context;
} mk61_service_edit_hook;
enum mk61_service_edit_hook_operation {
  MK61_EDIT_INSERT, MK61_EDIT_ALPHA, MK61_EDIT_MOVE, MK61_EDIT_BACKSPACE
};
typedef struct mk61_service_edit_key {
  char* source;
  uint32_t capacity, length, cursor, top, shift;
  uint32_t sms_active, sms_index, sms_deadline;
  int32_t sms_key;
  int32_t keys[13]; /* left/press, right/press, ok/press, esc/press, step L/R, K, alpha, PP */
  const char* ok_text;
  uint32_t options; /* SMS=1, alpha symbols=2, alpha clear line=4, default text=8,
                       resident key map=16 */
  int32_t backspace_key, key;
  uint32_t now, hook_mask;
  uint32_t (*hook)(uint32_t operation, mk61_service_edit_hook* event);
  void* context;
} mk61_service_edit_key;

typedef struct mk61_service_keyboard {
  uint8_t cx, bx, mul, div, power, xy, add, sub, neg, dot;
  uint8_t digit[10];
  uint8_t pp, bp, x_to_p, p_to_x, run, ret, frw, bkw, k, alpha;
  uint8_t degree, grade, radian, user, save, load;
  uint8_t left, right, ok, esc, shg_left, shg_right;
} mk61_service_keyboard;

/* Standard compiler helpers use their ARM EABI calling convention; string
 * functions use ISO C/AAPCS. See loadable_system_runtime.def for slot order. */
typedef void (*mk61_service_runtime_function)(void);
enum mk61_service_runtime_slot {
#define MK61_RUNTIME(name) MK61_RUNTIME_SLOT_##name,
#include "loadable_system_runtime.def"
#undef MK61_RUNTIME
  MK61_RUNTIME_COUNT
};

typedef struct mk61_app_services {
  uint32_t magic;
  uint16_t version, struct_size;
  const mk61_service_keyboard* keyboard_mapping;
  uint32_t (*call)(uint32_t operation, uint32_t a, uint32_t b,
                   uint32_t c, void* payload);
  double (*math)(uint32_t operation, double x, double y);
  int (*format)(char* output, uint32_t size, const char* format, va_list args);
  const mk61_service_runtime_function* runtime;
} mk61_app_services;

/* Check the base prefix before even reading the optional tail. Old firmware
 * and unavailable/version-mismatched services return NULL. */
static inline const mk61_app_services* mk61_app_get_services(
    const mk61_app_api* api, uint32_t required_capabilities) {
  if(!mk61_app_api_compatible(api,
        offsetof(mk61_app_api, query_service) + sizeof(api->query_service), 0) ||
      !api->query_service) return NULL;
  const mk61_app_services* services = (const mk61_app_services*)
      api->query_service(MK61_APP_SERVICE_COMMON, MK61_APP_SERVICES_VERSION);
  if(!services || services->magic != MK61_APP_SERVICES_MAGIC ||
      services->version != MK61_APP_SERVICES_VERSION ||
      services->struct_size < sizeof(*services) || !services->call) return NULL;
  if(required_capabilities &&
      (services->call(MK61_SERVICE_CAPABILITIES, 0, 0, 0, NULL) &
       required_capabilities) != required_capabilities) return NULL;
  return services;
}

#endif
