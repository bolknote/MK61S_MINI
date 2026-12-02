#include <assert.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <string>
#include <utility>

#include "SPIFlash.h"
#include "disk_activity.hpp"
#include "explorer_autoexec.hpp"
#include "ledcontrol.h"
#include "loadable_module_system_app.hpp"
#include "mk8_codec.hpp"
#include "mk8_literal.hpp"
#include "program_store.hpp"
#include "language_flash_store.hpp"
#include "mk8_codec.hpp"
#include <algorithm>
#include "config.h"
#include "zx0.hpp"
#include "shared_memory.hpp"
#include "storage_path.hpp"
#include "storage_workspace.hpp"
#include "fmk_font.hpp"
#include "prepared_font.hpp"

SPIFlash flash;
bool flash_is_ok = true;

#if MK61_DISK_ACTIVITY_SUPPORTED
namespace disk_activity_test {
bool active = false;
unsigned transitions = 0;
}
namespace disk_activity {
void setFileOperation(bool active) {
  assert(active != disk_activity_test::active);
  disk_activity_test::active = active;
  ++disk_activity_test::transitions;
}
}
#endif

namespace led {
void init(void) {}
void on(void) {}
void off(void) {}
void blink(usize, t_time_ms, t_time_ms) {}
void blink_continuous(t_time_ms, t_time_ms) {}
void blink_stop(void) {}
bool pattern_start(const PatternStep*, usize) { return true; }
void control(void) {}
void control(t_time_ms) {}
} // пространство имён led

namespace app_memory_test {
struct Header { u32 memory_size; };
static shared_memory::Lease g_app_cache;
static shared_memory::EvictionDecision prepare_app_eviction(void) {
  return shared_memory::EvictionDecision::KEEP;
}
#include "app_memory_acquire.inc"
}

namespace {

using program_store::Entry;
using program_store::NodeKind;
using program_store::ProgramType;

struct TestSource {
  const u8* data;
  u16 size;
};

static bool read_test_source(void* context, u32 offset,
                             u8* output, usize size) {
  const TestSource& source = *(TestSource*) context;
  if(output == nullptr || offset > source.size ||
     size > source.size - offset) return false;
  memcpy(output, source.data + offset, size);
  return true;
}

static void test_bounded_le_fields() {
  // End each allocation exactly after the field: sanitizers catch an access
  // beyond its width, including at every unaligned address and the u16 limit.
  for (unsigned offset : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U,
                          9U, 10U, 11U, 12U, 13U, 14U, 15U, 65534U, 65535U}) {
    for (unsigned width : {2U, 4U}) {
      const usize size = offset + width;
      u8* bytes = new u8[size];
      for (u32 value : {0U, 1U, 0xFFU, 0x100U, 0xFFFFU, 0x10000U,
                        0x80000000U, 0x12345678U, 0xFFFFFFFFU}) {
        memset(bytes, 0xA5, size);
        if (width == 2) program_store::test_put_le16(bytes, (u16)offset, (u16)value);
        else program_store::test_put_le32(bytes, (u16)offset, value);
        for (unsigned i = 0; i < offset; ++i) assert(bytes[i] == 0xA5);
        for (unsigned i = 0; i < width; ++i)
          assert(bytes[offset + i] == (u8)(value >> (8U * i)));
        assert((width == 2 ? program_store::test_get_le16(bytes, (u16)offset)
                           : program_store::test_get_le32(bytes, (u16)offset)) ==
               (width == 2 ? (u16)value : value));
      }
      delete[] bytes;
    }
  }
}

static void fresh(u32 capacity = SPIFlash::DEFAULT_CAPACITY) {
  SPIFlash::reset(capacity);
  program_store::init();
  assert(program_store::ready());
}

static void put_le32(u8* data, u16 offset, u32 value) {
  data[offset] = (u8) value;
  data[offset + 1] = (u8) (value >> 8);
  data[offset + 2] = (u8) (value >> 16);
  data[offset + 3] = (u8) (value >> 24);
}

static u32 crc32_bytes(const u8* data, usize len) {
  u32 crc = 0xFFFFFFFFUL;
  for(usize index = 0; index < len; index++) {
    crc ^= data[index];
    for(u8 bit = 0; bit < 8; bit++) {
      crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xEDB88320UL : crc >> 1;
    }
  }
  return crc;
}

static u32 locator_crc(u8* locator) {
  const u8 state = locator[5];
  u8 stored_crc[4];
  memcpy(stored_crc, locator + 68, sizeof(stored_crc));
  locator[5] = 0xFF;
  memset(locator + 68, 0, sizeof(stored_crc));
  const u32 crc = ~crc32_bytes(locator, 72);
  locator[5] = state;
  memcpy(locator + 68, stored_crc, sizeof(stored_crc));
  return crc;
}

static void expect_text(u16 id, const u8* expected, u16 expected_len) {
  u8 actual[program_store::MAX_IMAGE1_SIZE] = {};
  u16 actual_len = 0;
  assert(program_store::read_id(id, actual, sizeof(actual), &actual_len));
  assert(actual_len == expected_len);
  assert(memcmp(actual, expected, expected_len) == 0);
}

#if MK61_DISK_ACTIVITY_SUPPORTED
static void test_disk_activity_scope(void) {
  fresh();
  assert(!disk_activity_test::active);
  static const u8 data[] = "file data";
  u16 id = program_store::INVALID_ID;
  unsigned transitions = disk_activity_test::transitions;
  assert(program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::TEXT, "source",
      data, sizeof(data) - 1, &id));
  assert(!disk_activity_test::active);
  assert(disk_activity_test::transitions == transitions + 2);

  // Explorer navigation reads real catalog records but never opens a file.
  transitions = disk_activity_test::transitions;
  SPIFlash::resetOperationCounts();
  for(unsigned i = 0; i < 20; ++i) {
    Entry entry = {};
    assert(program_store::child_count(program_store::ROOT_ID) == 1);
    assert(program_store::child(program_store::ROOT_ID, 0, entry));
    assert(entry.id == id);
    assert(program_store::entry_by_id(id, entry));
    assert(program_store::exists(ProgramType::TEXT, "source"));
  }
  assert(SPIFlash::readOperations() != 0);
  assert(!disk_activity_test::active);
  assert(disk_activity_test::transitions == transitions);

  expect_text(id, data, sizeof(data) - 1);
  assert(!disk_activity_test::active);
  assert(disk_activity_test::transitions == transitions + 2);

  struct CopySource {
    u16 id;
    bool fail;
    unsigned calls;
  } copy = {id, false, 0};
  const program_store::FileSource source = {
    &copy, [](void* context, u32 offset, u8* output, usize size) -> bool {
      auto& copy = *static_cast<CopySource*>(context);
      assert(disk_activity_test::active);
      const unsigned transitions = disk_activity_test::transitions;
      ++copy.calls;
      u16 read = 0;
      assert(program_store::read_range_id(copy.id, (u16) offset, output,
                                          (u16) size, &read));
      assert(read == size);
      // The nested read must not end or restart the outer write's scope.
      assert(disk_activity_test::active);
      assert(disk_activity_test::transitions == transitions);
      return !copy.fail;
    }
  };
  for(bool fail : {false, true}) {
    copy.fail = fail;
    copy.calls = 0;
    transitions = disk_activity_test::transitions;
    assert(program_store::write_file_from_source(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::TEXT, "copy",
        sizeof(data) - 1, source) == !fail);
    assert(copy.calls != 0);
    assert(!disk_activity_test::active);
    assert(disk_activity_test::transitions == transitions + 2);
  }

  // An early read failure also releases the activity scope.
  transitions = disk_activity_test::transitions;
  assert(!program_store::read_range_id(id, 0, nullptr, 1, nullptr));
  assert(!disk_activity_test::active);
  assert(disk_activity_test::transitions == transitions + 2);
}
#endif

static void test_image_type_roundtrip_and_quota(void) {
  fresh();
  u8 source[program_store::MAX_IMAGE1_SIZE + 1U];
  for(u16 i = 0; i < sizeof(source); i++) {
    source[i] = (u8) (i * 29U + 7U);
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::IMAGE1, "screen", source,
      program_store::MAX_IMAGE1_SIZE, &id));
  assert(id != program_store::INVALID_ID);
  assert(!program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::IMAGE1, "too large", source,
      (u16) sizeof(source), NULL));
  assert(!program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::TEXT, "text too large", source,
      program_store::MAX_IMAGE1_SIZE, NULL));
  assert(program_store::count(ProgramType::IMAGE1) == 1);
  assert(strcmp(program_store::file_extension(ProgramType::IMAGE1),
                "wbmp") == 0);
  expect_text(id, source, program_store::MAX_IMAGE1_SIZE);

  program_store::init();
  assert(program_store::ready());
  assert(program_store::count(ProgramType::IMAGE1) == 1);
  Entry image = {};
  assert(program_store::entry_by_id(id, image));
  assert(image.type == ProgramType::IMAGE1);
  assert(image.data_len == program_store::MAX_IMAGE1_SIZE);
  expect_text(id, source, program_store::MAX_IMAGE1_SIZE);
}

static void test_chip8_type_roundtrip_and_quota(void) {
  fresh(512U * 1024U);
  static u8 source[program_store::MAX_CHIP8_SIZE + 1U];
  static u8 recovered[program_store::MAX_CHIP8_SIZE];
  for(u16 index = 0; index < sizeof(source); index++) {
    source[index] = (u8) (index * 17U + 0xC1U);
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::CHIP8, "fuse", source,
      program_store::MAX_CHIP8_SIZE, &id));
  assert(id != program_store::INVALID_ID);
  assert(!program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::CHIP8, "empty", source, 0));
  assert(!program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::CHIP8, "too large", source, sizeof(source)));
  assert(program_store::count(ProgramType::CHIP8) == 1);
  assert(strcmp(program_store::file_extension(ProgramType::CHIP8),
                "ch8") == 0);
  assert(program_store::type_magic(ProgramType::CHIP8) ==
         program_store::TYPE_MAGIC_CHIP8);
  assert(strcmp(program_store::type_magic_text(ProgramType::CHIP8),
                "C1") == 0);
  ProgramType decoded = ProgramType::MK61;
  assert(program_store::type_from_magic(
      program_store::TYPE_MAGIC_CHIP8, decoded));
  assert(decoded == ProgramType::CHIP8);

  u16 length = 0;
  assert(program_store::read_id(
      id, recovered, sizeof(recovered), &length));
  assert(length == program_store::MAX_CHIP8_SIZE);
  assert(memcmp(recovered, source, length) == 0);

  program_store::init();
  assert(program_store::ready());
  assert(program_store::count(ProgramType::CHIP8) == 1);
  Entry rom = {};
  assert(program_store::entry_by_id(id, rom));
  assert(rom.type == ProgramType::CHIP8);
  assert(rom.data_len == program_store::MAX_CHIP8_SIZE);
}

static void test_large_font_roundtrip_on_f411(void) {
  if(program_store::MAX_FONT_SIZE <= program_store::MAX_IMAGE1_SIZE) return;
  fresh(512U * 1024U);
  static u8 source[program_store::MAX_FONT_SIZE];
  static u8 recovered[program_store::MAX_FONT_SIZE];
  u32 state = 0x7E57F00DUL;
  for(u16 index = 0; index < sizeof(source); ++index) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    source[index] = (u8) state;
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::FONT, "UI16", source, sizeof(source), &id));
  u16 stored_len = 0;
  bool large = false;
  bool packed = true;
  assert(program_store::test_file_storage_info(
      id, stored_len, large, packed));
  assert(large && !packed && stored_len == sizeof(source));

  u16 recovered_len = 0;
  assert(program_store::read_id(
      id, recovered, sizeof(recovered), &recovered_len));
  assert(recovered_len == sizeof(source));
  assert(memcmp(recovered, source, sizeof(source)) == 0);

  program_store::init();
  assert(program_store::ready());
  Entry font = {};
  assert(program_store::entry_by_id(id, font));
  assert(font.type == ProgramType::FONT);
  assert(font.data_len == sizeof(source));
  assert(program_store::read_id(
      id, recovered, sizeof(recovered), &recovered_len));
  assert(memcmp(recovered, source, sizeof(source)) == 0);

  assert(!program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::FONT, "TOOBIG", source,
      (u16) (program_store::MAX_FONT_SIZE + 1U)));
}

static void test_sheet_type_roundtrip_quota_and_paths(void) {
  fresh(512U * 1024U);
  static u8 source[program_store::MAX_SHEET_SIZE + 1];
  static u8 recovered[program_store::MAX_SHEET_SIZE];
  for(u16 i=0;i<sizeof(source);++i) source[i]=(u8)(i*37U);
  u16 id=program_store::INVALID_ID;
  assert(!program_store::text_content(ProgramType::SHEET));
  assert(!program_store::transparent_compression_enabled(ProgramType::SHEET));
  assert(program_store::write_file(program_store::ROOT_ID,program_store::INVALID_ID,
      ProgramType::SHEET,"Budget",source,program_store::MAX_SHEET_SIZE,&id));
  assert(!program_store::write_file(program_store::ROOT_ID,program_store::INVALID_ID,
      ProgramType::SHEET,"too big",source,sizeof(source)));
  assert(program_store::count(ProgramType::SHEET)==1);
  ProgramType type=ProgramType::TEXT;
  assert(program_store::type_from_magic(program_store::TYPE_MAGIC_SHEET,type));
  assert(type==ProgramType::SHEET && strcmp(program_store::type_magic_text(type),"S1")==0);
  u16 size=0;
  assert(program_store::read_id(id,recovered,sizeof(recovered),&size));
  assert(size==sizeof(recovered) && memcmp(source,recovered,size)==0);
  program_store::init(); assert(program_store::ready() && program_store::count(ProgramType::SHEET)==1);
  Entry entry={};
  assert(storage_path::resolve_file(program_store::ROOT_ID,"Budget.mks",entry)==storage_path::Status::OK);
  assert(entry.id==id && entry.type==ProgramType::SHEET);
  char path[64]; assert(storage_path::format_entry(entry,path,sizeof(path))==storage_path::Status::OK);
  assert(strcmp(path,"/Budget.mks")==0);
}

static void test_markdown_type_roundtrip_without_catalog_migration(void) {
  fresh();
  static const u8 source[] =
      "# Manual\n\n**Bold**, ~~old~~ and ![screen](screen.wbmp).\n";
  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::MARKDOWN, "manual", source,
      (u16) (sizeof(source) - 1U), &id));
  assert(program_store::count(ProgramType::MARKDOWN) == 1);
  assert(strcmp(program_store::file_extension(ProgramType::MARKDOWN),
                "md") == 0);
  assert(program_store::type_magic(ProgramType::MARKDOWN) ==
         program_store::TYPE_MAGIC_MARKDOWN);
  assert(strcmp(program_store::type_magic_text(ProgramType::MARKDOWN),
                "T2") == 0);
  ProgramType decoded = ProgramType::TEXT;
  assert(program_store::type_from_magic(
      program_store::TYPE_MAGIC_MARKDOWN, decoded));
  assert(decoded == ProgramType::MARKDOWN);
  expect_text(id, source, sizeof(source) - 1U);

  program_store::init();
  assert(program_store::ready());
  assert(program_store::count(ProgramType::MARKDOWN) == 1);
  Entry entry = {};
  assert(program_store::entry(ProgramType::MARKDOWN, 0, entry));
  assert(entry.id == id);
  assert(entry.type == ProgramType::MARKDOWN);
  assert(entry.data_len == sizeof(source) - 1U);

  Entry resolved = {};
  assert(storage_path::resolve_file(
      program_store::ROOT_ID, "manual.md", resolved) ==
      storage_path::Status::OK);
  assert(resolved.id == id);
  char path[64];
  assert(storage_path::format_entry(entry, path, sizeof(path)) ==
         storage_path::Status::OK);
  assert(strcmp(path, "/manual.md") == 0);
}

static void test_transparent_small_zx0_records(void) {
  fresh(512U * 1024U);
  static u8 workspace[8192];
  static u8 source[1400];
  for(u16 index = 0; index < sizeof(source); index++) {
    source[index] = (u8) ("ZX0 bounded parser test\n"[index % 24U]);
  }
  TestSource memory = {source, sizeof(source)};
  const program_store::FileSource file_source = {
    &memory, read_test_source
  };
  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file_from_source(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::TEXT, "packed", sizeof(source), file_source,
      nullptr, 0, &id, workspace, sizeof(workspace)));

  u16 stored_len = 0;
  bool large = true;
  bool packed = false;
  assert(program_store::test_file_storage_info(
      id, stored_len, large, packed));
  assert(packed && !large);
  assert(stored_len + 64U <= sizeof(source));

  u8 range[173] = {};
  u16 copied = 0;
  assert(program_store::read_range_id(
      id, 511, range, sizeof(range), &copied));
  assert(copied == sizeof(range));
  assert(memcmp(range, source + 511, sizeof(range)) == 0);

  assert(program_store::move_rename(
      id, program_store::ROOT_ID, "renamed packed"));
  u16 renamed_stored_len = 0;
  assert(program_store::test_file_storage_info(
      id, renamed_stored_len, large, packed));
  assert(packed && !large && renamed_stored_len == stored_len);
  expect_text(id, source, sizeof(source));

  program_store::init();
  assert(program_store::ready());
  expect_text(id, source, sizeof(source));

  // На LCD1602 нет external/exclusive 8-KiB buffer. Обычный write_file()
  // обязан всё равно сжать memory source через локальный bounded fallback.
  u16 fallback_id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::TEXT, "fallback packed", source, sizeof(source),
      &fallback_id));
  assert(program_store::test_file_storage_info(
      fallback_id, stored_len, large, packed));
  assert(packed && !large && stored_len + 64U <= sizeof(source));
  expect_text(fallback_id, source, sizeof(source));
}

static void test_compression_policy_and_large_to_small_choice(void) {
  fresh(512U * 1024U);
  static u8 workspace[8192];
  static u8 random_data[1400];
  u32 state = 0xC001D00DUL;
  for(u16 index = 0; index < sizeof(random_data); index++) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    random_data[index] = (u8) (' ' + state % 95U);
  }
  TestSource random_memory = {random_data, sizeof(random_data)};
  const program_store::FileSource random_source = {
    &random_memory, read_test_source
  };
  u16 random_id = program_store::INVALID_ID;
  assert(program_store::write_file_from_source(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::TEXT, "random", sizeof(random_data), random_source,
      nullptr, 0, &random_id, workspace, sizeof(workspace)));
  u16 stored_len = 0;
  bool large = false;
  bool packed = true;
  assert(program_store::test_file_storage_info(
      random_id, stored_len, large, packed));
  assert(!packed && !large && stored_len == sizeof(random_data));

  static u8 mk61_data[900];
  memset(mk61_data, 'M', sizeof(mk61_data));
  TestSource mk61_memory = {mk61_data, sizeof(mk61_data)};
  const program_store::FileSource mk61_source = {
    &mk61_memory, read_test_source
  };
  u16 mk61_id = program_store::INVALID_ID;
  assert(program_store::write_file_from_source(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::MK61, "hot range", sizeof(mk61_data), mk61_source,
      nullptr, 0, &mk61_id, workspace, sizeof(workspace)));
  assert(program_store::test_file_storage_info(
      mk61_id, stored_len, large, packed));
  assert(!packed && stored_len == sizeof(mk61_data));

  static u8 chip8[2039];
  for(u16 index = 0; index < sizeof(chip8); index++) {
    chip8[index] = (u8) (index % 251U);
  }
  TestSource chip8_memory = {chip8, sizeof(chip8)};
  const program_store::FileSource chip8_source = {
    &chip8_memory, read_test_source
  };
  u16 chip8_id = program_store::INVALID_ID;
  assert(program_store::write_file_from_source(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::CHIP8, "logical large", sizeof(chip8), chip8_source,
      nullptr, 0, &chip8_id, workspace, sizeof(workspace)));
  assert(program_store::test_file_storage_info(
      chip8_id, stored_len, large, packed));
  assert(packed && !large && stored_len <= program_store::MAX_IMAGE1_SIZE);
  static u8 recovered[sizeof(chip8)];
  u16 recovered_len = 0;
  assert(program_store::read_id(
      chip8_id, recovered, sizeof(recovered), &recovered_len));
  assert(recovered_len == sizeof(chip8));
  assert(memcmp(recovered, chip8, sizeof(chip8)) == 0);
}

static void test_large_app_sequential_read_cost(void) {
  fresh(512U * 1024U);
  static u8 app[12412];
  u32 state = 0x61A99A61UL;
  for(u16 index = 0; index < sizeof(app); ++index) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    app[index] = (u8) state;
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::APP, "USBDISK", app, sizeof(app), &id));
  u16 stored_len = 0;
  bool large = false;
  bool zx0 = true;
  assert(program_store::test_file_storage_info(
      id, stored_len, large, zx0));
  assert(large && !zx0 && stored_len == sizeof(app));

  u8 output[512];
  SPIFlash::resetOperationCounts();
  for(u16 offset = 0; offset < sizeof(app);) {
    const u16 remaining = (u16) (sizeof(app) - offset);
    const u16 count = remaining < 64U ? remaining : 64U;
    u16 copied = 0;
    assert(program_store::read_range_id(
        id, offset, output, count, &copied));
    assert(copied == count && memcmp(output, app + offset, count) == 0);
    offset = (u16) (offset + count);
  }
  assert(SPIFlash::readOperations() <= 1800U);

  program_store::init();
  assert(program_store::ready());
  SPIFlash::resetOperationCounts();
  for(u16 offset = 0; offset < sizeof(app);) {
    const u16 remaining = (u16) (sizeof(app) - offset);
    const u16 count = remaining < sizeof(output)
        ? remaining : (u16) sizeof(output);
    u16 copied = 0;
    assert(program_store::read_range_id(
        id, offset, output, count, &copied));
    assert(copied == count && memcmp(output, app + offset, count) == 0);
    offset = (u16) (offset + count);
  }
  // The 512-byte loader window must avoid the pathological per-64-byte
  // metadata churn that made loading USBDISK.APP take about 30 seconds.
  assert(SPIFlash::readOperations() <= 300U);
  assert(SPIFlash::readBytes() <= 32U * 1024U);
}

static void test_small_zx0_replacement_reuses_logical_fat_extents(void) {
  static u8 chip8[program_store::MAX_CHIP8_SIZE];
  static u8 recovered[program_store::MAX_CHIP8_SIZE];
  fresh(512U * 1024U);
  u16 directory = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "Dense", 500, &directory));
  for(u16 index = 0; index < sizeof(chip8); ++index) chip8[index] = (u8) (index % 251U);
  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(directory, 800, ProgramType::CHIP8,
                                    "chain reuse", chip8, sizeof(chip8), &id));
  assert(id == 800);
  u16 stored_len = 0;
  bool large = true, zx0 = false;
  assert(program_store::test_file_storage_info(id, stored_len, large, zx0));
  assert(zx0 && !large && stored_len <= program_store::MAX_IMAGE1_SIZE);
  u16 count = 0, clusters[7] = {};
  assert(program_store::fat_chain_count(id, count) && count == 7);
  for(u16 i = 0; i < count; ++i) assert(program_store::fat_chain_cluster(id, i, clusters[i]));
  assert(clusters[0] != id + 2U);
  // Empty files exhaust IDs, independently of the seven data clusters.
  for(u16 i = 0; i < program_store::max_nodes() - 2U; ++i) {
    char name[12]; snprintf(name, sizeof(name), "Q%04u", (unsigned) i);
    assert(program_store::write_file(directory, program_store::INVALID_ID,
                                     ProgramType::TEXT, name, nullptr, 0));
  }
  assert(program_store::used_nodes() == 1024);
  assert(!program_store::write_file(directory, program_store::INVALID_ID,
                                    ProgramType::TEXT, "overflow", nullptr, 0));
  for(u16 i = 0; i < sizeof(chip8); ++i) chip8[i] = (u8) (i % 251U + 17U);
  assert(program_store::write_file(directory, id, ProgramType::CHIP8,
                                    "chain reuse", chip8, sizeof(chip8), &id));
  program_store::init();
  fprintf(stderr, "C9 density reboot ready=%d mount=%u used=%u total=%u\n", program_store::ready(), (unsigned) program_store::mount_status(), program_store::used_nodes(), program_store::total_count());
  assert(program_store::ready() && program_store::used_nodes() == 1024);
  for(u16 i = 0; i < count; ++i) {
    u16 cluster = 0;
    assert(program_store::fat_chain_cluster(id, i, cluster) && cluster == clusters[i]);
  }
  u16 length = 0;
  assert(program_store::read_id(id, recovered, sizeof(recovered), &length));
  assert(length == sizeof(chip8) && memcmp(recovered, chip8, sizeof(chip8)) == 0);
}

static void test_large_zx0_chip8_roundtrip(void) {
  fresh(512U * 1024U);
  static u8 workspace[8192];
  static u8 chip8[program_store::MAX_CHIP8_SIZE];
  u32 state = 0x31415926UL;
  for(u16 block = 0; block < sizeof(chip8) / 256U; block++) {
    const u16 base = (u16) (block * 256U);
    for(u16 index = 0; index < 160; index++) {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      chip8[base + index] = (u8) state;
    }
    memcpy(chip8 + base + 160, chip8 + base, 96);
  }
  TestSource memory = {chip8, sizeof(chip8)};
  const program_store::FileSource source = {
    &memory, read_test_source
  };
  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file_from_source(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::CHIP8, "large packed", sizeof(chip8), source,
      nullptr, 0, &id, workspace, sizeof(workspace)));

  u16 stored_len = 0;
  bool large = false;
  bool packed = false;
  assert(program_store::test_file_storage_info(
      id, stored_len, large, packed));
  assert(packed && large);
  assert(stored_len > program_store::MAX_IMAGE1_SIZE);
  assert(stored_len + 64U <= sizeof(chip8));

  u8 range[333] = {};
  u16 copied = 0;
  assert(program_store::read_range_id(
      id, 1701, range, sizeof(range), &copied));
  assert(copied == sizeof(range));
  assert(memcmp(range, chip8 + 1701, sizeof(range)) == 0);

  static u8 recovered[sizeof(chip8)];
  u16 recovered_len = 0;
  assert(program_store::read_id(
      id, recovered, sizeof(recovered), &recovered_len));
  assert(recovered_len == sizeof(chip8));
  assert(memcmp(recovered, chip8, sizeof(chip8)) == 0);

  assert(program_store::move_rename(
      id, program_store::ROOT_ID, "large renamed"));
  u16 renamed_len = 0;
  assert(program_store::test_file_storage_info(
      id, renamed_len, large, packed));
  assert(packed && large && renamed_len == stored_len);
  program_store::init();
  assert(program_store::ready());
  assert(program_store::read_id(
      id, recovered, sizeof(recovered), &recovered_len));
  assert(memcmp(recovered, chip8, sizeof(chip8)) == 0);
}

static u32 churn_random(u32& state) {
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state;
}

static ProgramType churn_type(u8 slot) {
  switch(slot % 5U) {
    case 0:
    case 1: return ProgramType::TEXT;
    case 2:
    case 3: return ProgramType::CHIP8;
    default: return ProgramType::MK61;
  }
}

static u16 fill_churn_payload(u8 slot, u16 generation, u8* output) {
  const u8 kind = (u8) (slot % 5U);
  if(kind == 0) {
    const u16 size = (u16) (700U + generation % 701U);
    for(u16 index = 0; index < size; index++) {
      output[index] = (u8) (
          "mixed-order-small-zx0\n"[(index + slot) % 22U]);
    }
    return size;
  }
  if(kind == 1) {
    const u16 size = (u16) (800U + generation % 601U);
    u32 state = 0xA5C31E27UL ^ ((u32) slot << 24) ^ generation;
    for(u16 index = 0; index < size; index++) {
      output[index] = (u8) (' ' + churn_random(state) % 95U);
    }
    return size;
  }
  if(kind == 2) {
    u32 state = 0xC0DEC0DEUL ^ ((u32) slot << 16) ^ generation;
    for(u16 block = 0;
        block < program_store::MAX_CHIP8_SIZE / 256U; block++) {
      const u16 base = (u16) (block * 256U);
      for(u16 index = 0; index < 160; index++) {
        output[base + index] = (u8) churn_random(state);
      }
      memcpy(output + base + 160, output + base, 96);
    }
    return program_store::MAX_CHIP8_SIZE;
  }
  if(kind == 3) {
    static constexpr u16 SIZE = 2039;
    for(u16 index = 0; index < SIZE; index++) {
      output[index] = (u8) ((index % 251U) + generation + slot);
    }
    return SIZE;
  }

  const u16 size = (u16) (800U + generation % 601U);
  memset(output, (u8) ('A' + (slot * 17U + generation) % 26U), size);
  return size;
}

struct ChurnFile {
  bool present;
  ProgramType type;
  u16 id;
  u16 generation;
  u16 size;
  char name[program_store::NAME_SIZE];
  u8 data[program_store::MAX_CHIP8_SIZE];
};

static void verify_churn_files(ChurnFile* files, u8 count) {
  static u8 recovered[program_store::MAX_CHIP8_SIZE];
  u16 visible = 0;
  for(u8 slot = 0; slot < count; slot++) {
    ChurnFile& file = files[slot];
    if(!file.present) continue;
    visible++;
    Entry entry = {};
    assert(program_store::entry_by_id(file.id, entry));
    assert(entry.kind == NodeKind::FILE);
    assert(entry.type == file.type);
    assert(entry.data_len == file.size);
    assert(strcmp(entry.name, file.name) == 0);
    u16 size = 0;
    assert(program_store::read_id(
        file.id, recovered, sizeof(recovered), &size));
    assert(size == file.size);
    assert(memcmp(recovered, file.data, size) == 0);

    u16 stored_len = 0;
    bool large = false;
    bool zx0 = false;
    assert(program_store::test_file_storage_info(
        file.id, stored_len, large, zx0));
    switch(slot % 5U) {
      case 0:
        assert(zx0 && !large && stored_len < file.size);
        break;
      case 1:
        assert(!zx0 && !large && stored_len == file.size);
        break;
      case 2:
        assert(zx0 && large &&
               stored_len > program_store::MAX_IMAGE1_SIZE &&
               stored_len < file.size);
        break;
      case 3:
        assert(zx0 && !large &&
               stored_len <= program_store::MAX_IMAGE1_SIZE);
        break;
      default:
        assert(!zx0 && !large && stored_len == file.size);
        break;
    }
  }
  assert(program_store::total_count() == visible);
}

static void test_mixed_order_compression_churn(void) {
  static constexpr u8 FILE_COUNT = 10;
  static constexpr u16 OPERATION_COUNT = 180;
  static ChurnFile files[FILE_COUNT];
  static u8 candidate[program_store::MAX_CHIP8_SIZE];
  static u8 workspace[8192];
  memset(files, 0, sizeof(files));
  fresh(256U * 1024U);
  const u32 erase_before = SPIFlash::eraseCount();
  const u64 programmed_before = SPIFlash::programmedBytes();
  u32 random = 0x6D2B79F5UL;
  u16 writes = 0;
  u32 logical_written = 0;

  for(u16 operation = 0;
      operation < FILE_COUNT + OPERATION_COUNT; operation++) {
    const u8 slot = operation < FILE_COUNT
        ? (u8) operation
        : (u8) (churn_random(random) % FILE_COUNT);
    ChurnFile& file = files[slot];
    const u8 action = operation < FILE_COUNT
        ? 0 : (u8) (churn_random(random) % 100U);

    if(!file.present || action < 66U) {
      const u16 next_generation = (u16) (file.generation + 1U);
      const u16 size =
          fill_churn_payload(slot, next_generation, candidate);
      char name[program_store::NAME_SIZE];
      snprintf(name, sizeof(name), "mix-%02u-%04u",
               (unsigned) slot, (unsigned) next_generation);
      TestSource memory = {candidate, size};
      const program_store::FileSource source = {
        &memory, read_test_source
      };
      u16 id = program_store::INVALID_ID;
      assert(program_store::write_file_from_source(
          program_store::ROOT_ID,
          file.present ? file.id : program_store::INVALID_ID,
          churn_type(slot), name, size, source,
          nullptr, 0, &id, workspace, sizeof(workspace)));
      file.present = true;
      file.type = churn_type(slot);
      file.id = id;
      file.generation = next_generation;
      file.size = size;
      strcpy(file.name, name);
      memcpy(file.data, candidate, size);
      writes++;
      logical_written += size;
    } else if(action < 84U) {
      char name[program_store::NAME_SIZE];
      snprintf(name, sizeof(name), "ren-%02u-%04u",
               (unsigned) slot, (unsigned) operation);
      assert(program_store::move_rename(
          file.id, program_store::ROOT_ID, name));
      strcpy(file.name, name);
    } else {
      assert(program_store::remove_id(file.id));
      file.present = false;
    }

    if(operation % 13U == 12U) {
      program_store::init();
      assert(program_store::ready());
      verify_churn_files(files, FILE_COUNT);
    }
  }

  program_store::init();
  assert(program_store::ready());
  verify_churn_files(files, FILE_COUNT);
  const u32 erased = SPIFlash::eraseCount() - erase_before;
  const u64 programmed = SPIFlash::programmedBytes() - programmed_before;
  bool recycled_sector = false;
  const storage_geometry::Geometry& geometry = program_store::geometry();
  for(u32 sector = geometry.data_first_sector;
      sector < geometry.data_first_sector + geometry.data_sector_count;
      sector++) {
    if(SPIFlash::sectorEraseCount(sector) >= 2U) {
      recycled_sector = true;
      break;
    }
  }
  assert(recycled_sector);
  assert(erased <= (u32) writes * 8U + 64U);
  assert(programmed <= (u64) logical_written * 5U + 512U * 1024U);
}

static void fill_power_cut_payload(bool large, u16 generation,
                                   u8* output, u16& size) {
  if(!large) {
    size = 1400;
    for(u16 index = 0; index < size; index++) {
      output[index] = (u8) (
          "power-cut-small-zx0\n"[(index + generation) % 20U]);
    }
    return;
  }
  size = program_store::MAX_CHIP8_SIZE;
  u32 state = 0x1234ABCDUL ^ generation;
  for(u16 block = 0; block < size / 256U; block++) {
    const u16 base = (u16) (block * 256U);
    for(u16 index = 0; index < 160; index++) {
      output[base + index] = (u8) churn_random(state);
    }
    memcpy(output + base + 160, output + base, 96);
  }
}

static bool write_power_cut_payload(bool large, const u8* data, u16 size,
                                    u8* workspace, u16* id = nullptr) {
  if(!large) {
    return program_store::write_file(
        program_store::ROOT_ID,
        id != nullptr && *id != program_store::INVALID_ID
            ? *id : program_store::INVALID_ID,
        ProgramType::TEXT, "power-small", data, size, id);
  }
  TestSource memory = {data, size};
  const program_store::FileSource source = {
    &memory, read_test_source
  };
  return program_store::write_file_from_source(
      program_store::ROOT_ID,
      id != nullptr && *id != program_store::INVALID_ID
          ? *id : program_store::INVALID_ID,
      ProgramType::CHIP8, "power-large",
      size, source, nullptr, 0, id, workspace, 8192);
}

static void test_zx0_replacement_power_cuts(void) {
  static u8 old_data[program_store::MAX_CHIP8_SIZE];
  static u8 new_data[program_store::MAX_CHIP8_SIZE];
  static u8 recovered[program_store::MAX_CHIP8_SIZE];
  static u8 workspace[8192];

  for(u8 mode = 0; mode < 2; ++mode) {
    const bool large = mode != 0;
    u16 old_size = 0;
    u16 new_size = 0;
    fill_power_cut_payload(large, 1, old_data, old_size);
    fill_power_cut_payload(large, 2, new_data, new_size);

    fresh(256U * 1024U);
    u16 id = program_store::INVALID_ID;
    assert(write_power_cut_payload(
        large, old_data, old_size, workspace, &id));
    SPIFlash::resetOperationCounts();
    assert(write_power_cut_payload(
        large, new_data, new_size, workspace, &id));
    const u32 operations = SPIFlash::mutationOperations();
    assert(operations > 4U && operations < 160U);

    for(u32 cut = 0; cut <= operations; cut++) {
      fresh(256U * 1024U);
      id = program_store::INVALID_ID;
      assert(write_power_cut_payload(
          large, old_data, old_size, workspace, &id));
      SPIFlash::resetOperationCounts();
      SPIFlash::failAfterOperations((i32) cut);
      const bool committed = write_power_cut_payload(
          large, new_data, new_size, workspace, &id);
      SPIFlash::clearFailure();

      program_store::init();
      assert(program_store::ready());
      u16 recovered_size = 0;
      assert(program_store::read_id(
          id, recovered, sizeof(recovered), &recovered_size));
      assert(recovered_size == old_size);
      const bool is_new =
          memcmp(recovered, new_data, recovered_size) == 0;
      const bool is_old =
          memcmp(recovered, old_data, recovered_size) == 0;
      assert(is_old || is_new);
      if(committed) assert(is_new);

      assert(write_power_cut_payload(
          large, new_data, new_size, workspace, &id));
      program_store::init();
      assert(program_store::ready());
      assert(program_store::read_id(
          id, recovered, sizeof(recovered), &recovered_size));
      assert(recovered_size == new_size);
      assert(memcmp(recovered, new_data, new_size) == 0);
    }
  }
}

static void expect_text(const char* name, const char* expected) {
  u8 actual[128] = {};
  u16 actual_len = 0;
  assert(program_store::read(ProgramType::TEXT, name, actual, sizeof(actual),
                             &actual_len));
  assert(actual_len == strlen(expected));
  assert(memcmp(actual, expected, actual_len) == 0);
}

static Entry by_id(u16 id) {
  Entry result = {};
  assert(program_store::entry_by_id(id, result));
  return result;
}

static void test_dynamic_geometry_and_lazy_format(void) {
  const u32 capacities[] = {
    128U * 1024U, 256U * 1024U, 512U * 1024U,
    1024U * 1024U,
    2U * 1024U * 1024U, 8U * 1024U * 1024U,
    16U * 1024U * 1024U
  };
  u16 previous_nodes = 0;
  for(u32 capacity : capacities) {
    fresh(capacity);
    const storage_geometry::Geometry& geometry = program_store::geometry();
    assert(geometry.capacity_bytes == capacity);
    assert(geometry.physical_sectors == capacity / SPIFlash::SECTOR_SIZE);
    assert(geometry.settings_sector + 1 == geometry.physical_sectors);
    assert(program_store::settings_address() ==
           geometry.settings_sector * SPIFlash::SECTOR_SIZE);
    assert(program_store::max_nodes() == geometry.max_nodes);
    assert(geometry.max_nodes >= previous_nodes);
    assert(geometry.max_nodes <= storage_geometry::MAX_NODES);
    // The first sector can coincide with a destructive capacity-probe boundary.
    // A neighbouring untouched data sector must still be allocated lazily.
    assert(SPIFlash::sectorEraseCount(geometry.data_first_sector + 2U) == 0);
    previous_nodes = geometry.max_nodes;
  }
  assert(previous_nodes > 3000);
}

static void test_roundtrip_ranges_and_noop(void) {
  fresh();
  u8 source[program_store::MAX_MK61_TEXT_SIZE];
  for(u16 i = 0; i < sizeof(source); i++) {
    source[i] = (u8) (' ' + (i * 37U + 11U) % 95U);
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(program_store::ROOT_ID, 71,
                                   ProgramType::TEXT, "payload", source,
                                   sizeof(source), &id));
  assert(id == 71);
  expect_text(id, source, sizeof(source));

  u8 range[337] = {};
  u16 range_len = 0;
  assert(program_store::read_range_id(id, 419, range, sizeof(range),
                                      &range_len));
  assert(range_len == sizeof(range));
  assert(memcmp(range, source + 419, sizeof(range)) == 0);

  const u32 erases = SPIFlash::eraseCount();
  const u64 programmed = SPIFlash::programmedBytes();
  assert(program_store::write_file(program_store::ROOT_ID, id,
                                   ProgramType::TEXT, "payload", source,
                                   sizeof(source), &id));
  assert(SPIFlash::eraseCount() == erases);
  assert(SPIFlash::programmedBytes() == programmed);

  program_store::init();
  assert(program_store::ready());
  expect_text(id, source, sizeof(source));
}

static void test_tinybasic_expanded_source_quota(void) {
  fresh();
  static u8 source[program_store::MAX_TINYBASIC_TEXT_SIZE + 1U];
  static u8 restored[program_store::MAX_TINYBASIC_TEXT_SIZE];
  for(u16 index = 0; index < sizeof(source); index++) {
    source[index] = (u8) (' ' + (index * 29U + index / 7U) % 95U);
  }

  u16 id = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::TINYBASIC, "LARGE", source,
      program_store::MAX_TINYBASIC_TEXT_SIZE, &id));
  u16 length = 0;
  assert(program_store::read_id(id, restored, sizeof(restored), &length));
  assert(length == sizeof(restored));
  assert(memcmp(source, restored, sizeof(restored)) == 0);
  assert(!program_store::write_file(
      program_store::ROOT_ID, id, ProgramType::TINYBASIC, "LARGE",
      source, program_store::MAX_TINYBASIC_TEXT_SIZE + 1U));
}

static void test_arbitrary_nested_directories(void) {
  fresh();
  u16 projects = 0;
  u16 archive = 0;
  u16 nested = 0;
  assert(program_store::create_directory(program_store::ROOT_ID, "Projects",
                                         40, &projects));
  assert(program_store::create_directory(program_store::ROOT_ID, "_Archive",
                                         41, &archive));
  assert(program_store::create_directory(projects, "2026.07", 42, &nested));
  assert(projects == 40 && archive == 41 && nested == 42);

  const u8 first[] = {'1', '2', '3'};
  const u8 second[] = {'9', '8', '7', '6'};
  u16 first_id = 0;
  u16 second_id = 0;
  assert(program_store::write_file(nested, 43, ProgramType::MK61, "demo",
                                   first, sizeof(first), &first_id));
  assert(program_store::write_file(archive, 44, ProgramType::MK61, "demo",
                                   second, sizeof(second), &second_id));
  assert(first_id == 43 && second_id == 44);
  expect_text(first_id, first, sizeof(first));
  expect_text(second_id, second, sizeof(second));

  Entry directory = by_id(nested);
  assert(directory.kind == NodeKind::DIRECTORY);
  assert(directory.parent_id == projects);
  assert(strcmp(directory.name, "2026.07") == 0);
  assert(program_store::child_count(program_store::ROOT_ID) == 2);
  assert(program_store::child_count(projects) == 1);
  assert(program_store::child_count(nested) == 1);

  assert(!program_store::move_rename(projects, nested, "cycle"));
  assert(program_store::move_rename(first_id, archive, "moved demo"));
  Entry moved = by_id(first_id);
  assert(moved.id == first_id && moved.parent_id == archive);
  assert(strcmp(moved.name, "moved demo") == 0);
  expect_text(first_id, first, sizeof(first));

  assert(!program_store::remove_id(archive));
  assert(program_store::remove_id(nested));
  assert(program_store::remove_id(projects));
  assert(program_store::remove_id(first_id));
  assert(program_store::remove_id(second_id));
  assert(program_store::remove_id(archive));
  assert(program_store::total_count() == 0);

  program_store::init();
  assert(program_store::total_count() == 0);
}

static void test_cached_path_lookups_observe_mutations(void) {
  fresh();
  const u32 initial_revision=program_store::media_revision();
  assert(program_store::format());
  assert(program_store::media_revision()!=initial_revision);
  u16 directory=program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID,
      "CacheTest",program_store::INVALID_ID,&directory));
  const u8 data[]={'A','B','C'};
  for(unsigned i=0;i<40;++i) {
    char name[16];snprintf(name,sizeof(name),"F%02u",i);
    assert(program_store::write_file(directory,program_store::INVALID_ID,
        ProgramType::TEXT,name,data,1));
  }
  Entry entry;
  assert(program_store::child(directory,39,entry));
  char leaf[storage_path::VISIBLE_NAME_SIZE];
  assert(storage_path::visible_name(entry,leaf,sizeof(leaf)));
  const u16 id=entry.id;
  SPIFlash::resetOperationCounts();
  assert(storage_path::resolve_file(directory,leaf,entry)==storage_path::Status::OK);
  const auto cold=SPIFlash::readOperations();
  SPIFlash::resetOperationCounts();
  for(unsigned i=0;i<20;++i) {
    assert(storage_path::resolve_file(directory,leaf,entry)==storage_path::Status::OK);
    assert(entry.id==id && entry.data_len==1);
  }
  const auto warm=SPIFlash::readOperations()/20;
  assert(warm<cold/3);
  assert(program_store::write_file(directory,id,ProgramType::TEXT,entry.name,data,3));
  assert(storage_path::resolve_file(directory,leaf,entry)==storage_path::Status::OK);
  assert(entry.id==id && entry.data_len==3);
  assert(program_store::move_rename(id,directory,"Renamed"));
  assert(storage_path::resolve_file(directory,leaf,entry)==storage_path::Status::NOT_FOUND);
  assert(storage_path::resolve_file(directory,"renamed.TXT",entry)==storage_path::Status::OK);
  assert(entry.id==id);
  assert(program_store::remove_id(id));
  assert(storage_path::resolve_file(directory,"Renamed.txt",entry)==storage_path::Status::NOT_FOUND);
  assert(program_store::write_file(directory,program_store::INVALID_ID,
      ProgramType::TEXT,"Renamed",data,2));
  assert(storage_path::resolve_file(directory,"RENAMED.txt",entry)==storage_path::Status::OK);
  assert(entry.data_len==2);
  const u32 revision=program_store::media_revision();
  program_store::init();assert(program_store::media_revision()==revision);
  assert(storage_path::resolve_file(directory,"Renamed.txt",entry)==storage_path::Status::OK);
  printf("path lookup cache: cold=%u warm=%u reads, replace/rename/delete/reboot PASS\n",cold,warm);
}

static void test_file_type_metadata() {
  static constexpr char magics[][3] = {
    "M1", "??", "F1", "B2", "T1", "M2", "f2", "I1",
    "A1", "C1", "T2", "M3", "S1", "C2", "R1", "S2"
  };
  for(unsigned value = 0; value < 256; ++value) {
    const auto type = (ProgramType) value;
    const char* expected = value < 16 ? magics[value] : "??";
    assert(strcmp(program_store::type_magic_text(type), expected) == 0);
    if(value == 1 || value >= 16) continue;
    ProgramType parsed = ProgramType::EXTERNAL_BINARY;
    assert(program_store::type_from_magic(program_store::type_magic(type), parsed));
    assert(parsed == type);
    char path[storage_path::VISIBLE_NAME_SIZE];
    snprintf(path, sizeof(path), "sample.%s", program_store::file_extension(type));
    storage_path::FileTarget target = {};
    assert(storage_path::file_target(program_store::ROOT_ID, path, target) ==
           storage_path::Status::OK);
    assert(target.type == type && strcmp(target.name, "sample") == 0);
  }
}

static void test_paths_and_recursive_tree_operations(void) {
  fresh();
  u16 projects = program_store::INVALID_ID;
  u16 year = program_store::INVALID_ID;
  u16 archive = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "Projects",
                                         20, &projects));
  assert(program_store::create_directory(projects, "2026 Work", 21, &year));
  assert(program_store::create_directory(program_store::ROOT_ID, "Archive",
                                         22, &archive));
  const u8 data[] = {'1', '2', '3'};
  u16 m61 = program_store::INVALID_ID;
  u16 focal = program_store::INVALID_ID;
  assert(program_store::write_file(year, 23, ProgramType::MK61, "Demo",
                                   data, sizeof(data), &m61));
  assert(program_store::write_file(year, 24, ProgramType::FOCAL, "Demo",
                                   data, sizeof(data), &focal));
  u16 image = program_store::INVALID_ID;
  assert(program_store::write_file(year, 25, ProgramType::IMAGE1, "Map",
                                   data, sizeof(data), &image));

  u16 directory = program_store::INVALID_ID;
  assert(storage_path::resolve_directory(program_store::ROOT_ID,
      "'/projects/2026 Work'", directory) == storage_path::Status::OK);
  assert(directory == year);
  assert(storage_path::resolve_directory(year, ".././2026 Work/", directory) ==
         storage_path::Status::OK);
  assert(directory == year);

  u16 split_parent = program_store::INVALID_ID;
  char split_leaf[storage_path::VISIBLE_NAME_SIZE];
  assert(storage_path::split_parent(year, "../../FOCAL.APP", split_parent,
      split_leaf, sizeof(split_leaf)) == storage_path::Status::OK);
  assert(split_parent == program_store::ROOT_ID);
  assert(strcmp(split_leaf, "FOCAL.APP") == 0);
  assert(storage_path::split_parent(year, "../BASIC.APP", split_parent,
      split_leaf, sizeof(split_leaf)) == storage_path::Status::OK);
  assert(split_parent == projects);
  assert(strcmp(split_leaf, "BASIC.APP") == 0);
  // The public parser can extract the last component into the same path
  // storage; trimming/quotes make even a root-level leaf partially overlap.
  char inplace_path[64] = "  \"../BASIC.APP\"  ";
  assert(storage_path::split_parent(year, inplace_path, split_parent,
      inplace_path, sizeof(inplace_path)) == storage_path::Status::OK);
  assert(split_parent == projects && strcmp(inplace_path, "BASIC.APP") == 0);
  Entry alias_entry = {};
  alias_entry.kind = NodeKind::FILE;
  alias_entry.type = ProgramType::TEXT;
  strcpy(alias_entry.name, "Example");
  assert(storage_path::visible_name(alias_entry, alias_entry.name + 1,
      sizeof(alias_entry.name) - 1));
  assert(strcmp(alias_entry.name + 1, "Example.txt") == 0);
  assert(storage_path::split_parent(year, "/WBMP.APP/", split_parent,
      split_leaf, sizeof(split_leaf)) == storage_path::Status::INVALID);

  Entry entry = {};
  assert(storage_path::resolve_file(program_store::ROOT_ID,
      "/PROJECTS/2026 Work/demo.m61", entry) == storage_path::Status::OK);
  assert(entry.id == m61);
  assert(storage_path::resolve_file(year, "Demo", entry) ==
         storage_path::Status::AMBIGUOUS);
  assert(storage_path::resolve_file(year, "demo",
      ProgramType::FOCAL, entry) == storage_path::Status::OK);
  assert(entry.id == focal);
  assert(storage_path::resolve_file(year, "demo.m61",
      ProgramType::FOCAL, entry) == storage_path::Status::WRONG_TYPE);
  assert(storage_path::resolve_file(year, "map.wbmp", entry) ==
         storage_path::Status::OK);
  assert(entry.id == image && entry.type == ProgramType::IMAGE1);
  assert(storage_path::resolve_file(year, "map.wbm", entry) ==
         storage_path::Status::OK);
  assert(entry.id == image);

  storage_path::FileTarget target = {};
  assert(storage_path::file_target(year, "../new program.m61",
      ProgramType::MK61, target) == storage_path::Status::OK);
  assert(target.parent_id == projects);
  assert(target.type == ProgramType::MK61);
  assert(strcmp(target.name, "new program") == 0);
  assert(storage_path::file_target(year, "bad.foc", ProgramType::MK61,
      target) == storage_path::Status::WRONG_TYPE);
  assert(storage_path::file_target(year, "uploaded.foc", target) ==
         storage_path::Status::OK);
  assert(target.parent_id == year && target.type == ProgramType::FOCAL);
  assert(strcmp(target.name, "uploaded") == 0);
  assert(storage_path::file_target(year, "uploaded.wbm", target) ==
         storage_path::Status::OK);
  assert(target.type == ProgramType::IMAGE1);
  assert(storage_path::file_target(year, "missing-extension", target) ==
         storage_path::Status::INVALID);

  assert(storage_path::file_target(year, "multi.part.StAtE.TxT", target) ==
         storage_path::Status::OK);
  assert(target.type == ProgramType::MK61_STATE && strcmp(target.name, "multi.part") == 0);
  assert(storage_path::file_target(year, "alias.M2", target) == storage_path::Status::OK);
  assert(target.type == ProgramType::MK61_STATE && strcmp(target.name, "alias") == 0);
  assert(storage_path::file_target(year, "alias.t1", target) == storage_path::Status::OK);
  assert(target.type == ProgramType::TEXT && strcmp(target.name, "alias") == 0);

  char path[128];
  assert(storage_path::format_directory(year, path, sizeof(path)) ==
         storage_path::Status::OK);
  assert(strcmp(path, "/Projects/2026 Work") == 0);
  entry = by_id(m61);
  assert(storage_path::format_entry(entry, path, sizeof(path)) ==
         storage_path::Status::OK);
  assert(strcmp(path, "/Projects/2026 Work/Demo.m61") == 0);

  u16 parent = program_store::INVALID_ID;
  char name[program_store::NAME_SIZE];
  assert(storage_path::move_target(year, entry, "/Archive", parent, name,
                                   sizeof(name)) == storage_path::Status::OK);
  assert(parent == archive && strcmp(name, "Demo") == 0);
  assert(storage_path::move_target(year, entry, "../Renamed.m61", parent,
                                   name, sizeof(name)) ==
         storage_path::Status::OK);
  assert(parent == projects && strcmp(name, "Renamed") == 0);
  assert(storage_path::directory_within(year, projects));
  assert(!storage_path::directory_within(archive, projects));

  u16 created = program_store::INVALID_ID;
  assert(storage_path::create_directory(program_store::ROOT_ID,
      "/Generated/Deep/Leaf", true, created) == storage_path::Status::OK);
  assert(storage_path::resolve_directory(program_store::ROOT_ID,
      "/generated/deep/leaf", directory) == storage_path::Status::OK);
  assert(directory == created);
  assert(storage_path::create_directory(program_store::ROOT_ID,
      "/Generated/Missing/Nope", false, directory) ==
      storage_path::Status::NOT_FOUND);
  assert(storage_path::create_directory(program_store::ROOT_ID,
      "/", true, directory) == storage_path::Status::OK);
  assert(directory == program_store::ROOT_ID);

  assert(storage_path::move_target(year, entry,
      "/Projects/2026 Work/Demo.foc", parent, name, sizeof(name)) ==
      storage_path::Status::EXISTS);

  u16 generated = program_store::INVALID_ID;
  assert(storage_path::resolve_directory(program_store::ROOT_ID,
      "/Generated", generated) == storage_path::Status::OK);
  u16 removed = 0;
  assert(program_store::remove_tree(generated, &removed));
  assert(removed == 3);
  assert(program_store::remove_tree(projects, &removed));
  assert(removed == 5); // два каталога и три файла
  assert(!program_store::entry_by_id(projects, entry));
  assert(program_store::child_count(program_store::ROOT_ID) == 1);
  program_store::init();
  assert(program_store::child_count(program_store::ROOT_ID) == 1);
  assert(by_id(archive).kind == NodeKind::DIRECTORY);
}

static void test_explorer_autoexec_is_a_direct_script_child(void) {
  fresh();
  u16 app = program_store::INVALID_ID;
  u16 nested = program_store::INVALID_ID;
  u16 other = program_store::INVALID_ID;
  assert(program_store::create_directory(
      program_store::ROOT_ID, "Application", 20, &app));
  assert(program_store::create_directory(app, "Nested", 21, &nested));
  assert(program_store::create_directory(
      program_store::ROOT_ID, "Other", 22, &other));

  static const u8 SCRIPT[] = "print \"started\"\n";
  u16 autoexec_id = program_store::INVALID_ID;
  assert(program_store::write_file(
      app, 23, ProgramType::MK61, "AUTOEXEC", SCRIPT,
      (u16) (sizeof(SCRIPT) - 1U), &autoexec_id));
  assert(program_store::write_file(
      other, 24, ProgramType::TEXT, "autoexec", SCRIPT,
      (u16) (sizeof(SCRIPT) - 1U)));

  Entry found = {};
  assert(explorer_autoexec::find(app, found));
  assert(found.id == autoexec_id);
  assert(found.parent_id == app);
  assert(found.type == ProgramType::MK61);

  // TinyBASIC folders auto-start too, while M61 remains the deterministic
  // priority when a folder happens to contain both files.
  u16 basic = program_store::INVALID_ID;
  assert(program_store::write_file(
      nested, 25, ProgramType::TINYBASIC, "autoexec", SCRIPT,
      (u16) (sizeof(SCRIPT) - 1U), &basic));
  assert(explorer_autoexec::find(nested, found));
  assert(found.id == basic);
  assert(found.parent_id == nested);
  assert(found.type == ProgramType::TINYBASIC);

  u16 nested_m61 = program_store::INVALID_ID;
  assert(program_store::write_file(
      nested, 26, ProgramType::MK61, "autoexec", SCRIPT,
      (u16) (sizeof(SCRIPT) - 1U), &nested_m61));
  assert(explorer_autoexec::find(nested, found));
  assert(found.id == nested_m61);
  assert(found.type == ProgramType::MK61);

  assert(program_store::remove_tree(nested_m61));
  assert(program_store::remove_tree(basic));
  assert(!explorer_autoexec::find(nested, found));
  assert(!explorer_autoexec::find(other, found));
  assert(!explorer_autoexec::find(0x7FFEU, found));

  u16 quest;
  const u8 index[] = {'C','2'};
  const u8 play[] = "GaMe.URQ\r\n";
  assert(program_store::write_file(nested, 25, ProgramType::URQ, "game", index, sizeof(index), &quest));
  assert(program_store::write_file(nested, 26, ProgramType::TEXT, "Play", play, sizeof(play)-1));
  assert(explorer_autoexec::find_game(nested,found) && found.id==quest);
  assert(program_store::move_rename(nested, other, M8("Квест")));
  program_store::init();
  assert(explorer_autoexec::find_game(nested,found) && found.id==quest);
  assert(!explorer_autoexec::find_game(other,found));
}

static void test_system_apps_are_resolved_only_from_system_directory(void) {
  fresh();
  const u8 payload[] = {0xA5};
  u16 root_focal = program_store::INVALID_ID;
  assert(program_store::write_file(
      program_store::ROOT_ID, 40, ProgramType::APP, "FOCAL",
      payload, sizeof(payload), &root_focal));

  Entry selected = {};
  assert(!loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));

  u16 elsewhere = program_store::INVALID_ID;
  assert(program_store::create_directory(
      program_store::ROOT_ID, "Elsewhere", 41, &elsewhere));
  assert(program_store::write_file(
      elsewhere, 42, ProgramType::APP, "FOCAL",
      payload, sizeof(payload), NULL));
  assert(!loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));

  u16 system = program_store::INVALID_ID;
  assert(program_store::create_directory(
      program_store::ROOT_ID, "sYsTeM", 43, &system));
  assert(program_store::write_file(
      system, 44, ProgramType::TEXT, "FOCAL",
      payload, sizeof(payload), NULL));
  assert(program_store::write_file(
      system, 45, ProgramType::APP, "BASIC",
      payload, sizeof(payload), NULL));
  assert(!loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));

  u16 system_focal = program_store::INVALID_ID;
  assert(program_store::write_file(
      system, 46, ProgramType::APP, "fOcAl",
      payload, sizeof(payload), &system_focal));
  assert(loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));
  assert(selected.id == system_focal && selected.parent_id == system);

  program_store::init();
  assert(program_store::ready());
  assert(loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));
  assert(selected.id == system_focal);

  assert(program_store::remove_id(system_focal));
  assert(!loadable_module::find_system_app(
      loadable_module::Kind::FOCAL, selected));
  assert(selected.id == 0 && selected.data_len == 0);

  u16 system_wbmp = program_store::INVALID_ID;
  assert(program_store::write_file(
      system, 47, ProgramType::APP, "wBmP",
      payload, sizeof(payload), &system_wbmp));
  assert(loadable_module::find_system_app(
      loadable_module::Kind::WBMP_VIEWER, selected));
  assert(selected.id == system_wbmp);
  assert(!loadable_module::find_system_app(
      loadable_module::Kind::APPLICATION, selected));
  assert(root_focal != system_focal);
}

static void test_directory_depth_limit_includes_moved_subtrees(void) {
  fresh();
  u16 subtree = program_store::INVALID_ID;
  u16 leaf = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "subtree",
                                         program_store::INVALID_ID, &subtree));
  assert(program_store::create_directory(subtree, "leaf",
                                         program_store::INVALID_ID, &leaf));

  u16 parent = program_store::ROOT_ID;
  u16 chain[program_store::MAX_DIRECTORY_DEPTH - 1] = {};
  for(u8 depth = 0; depth < sizeof(chain) / sizeof(chain[0]); depth++) {
    char name[8];
    snprintf(name, sizeof(name), "d%02u", (unsigned) depth + 1);
    assert(program_store::create_directory(parent, name,
                                           program_store::INVALID_ID,
                                           &chain[depth]));
    parent = chain[depth];
  }

  // Высота поддерева равна единице. Если поместить его корень на глубину 32,
  // лист окажется на глубине 33, поэтому операция должна атомарно завершиться ошибкой.
  assert(!program_store::move_rename(subtree, chain[30], "too deep"));
  assert(by_id(subtree).parent_id == program_store::ROOT_ID);
  assert(by_id(leaf).parent_id == subtree);

  // Обходчик FAT может представить глубины 31 и 32.
  assert(program_store::move_rename(subtree, chain[29], "fits"));
  assert(by_id(subtree).parent_id == chain[29]);
  assert(by_id(leaf).parent_id == subtree);
  assert(program_store::move_rename(leaf, subtree, "renamed leaf"));

  u16 rejected = program_store::INVALID_ID;
  assert(!program_store::create_directory(leaf, "level 33",
                                          program_store::INVALID_ID,
                                          &rejected));
  assert(rejected == program_store::INVALID_ID);
}

static void test_names_and_exact_preferred_ids(void) {
  fresh();
  const char max_name[] = "1234567890123456789012345678901";
  static_assert(sizeof(max_name) == program_store::NAME_SIZE,
                "fixture must exercise the 31-byte C5 name limit");
  u16 id = 0;
  assert(program_store::create_directory(program_store::ROOT_ID, max_name,
                                         123, &id));
  assert(id == 123);
  assert(strcmp(by_id(id).name, max_name) == 0);
  assert(!program_store::create_directory(program_store::ROOT_ID,
      "12345678901234567890123456789012", 124, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                          "bad:name", 124, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                          "trailing.", 124, NULL));
  const char invalid_m8[] = {(char) 0x98, 0};
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                          invalid_m8, 124, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                          "CON", 124, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                          "lpt9.log", 124, NULL));

  u16 case_id = 0;
  assert(program_store::create_directory(program_store::ROOT_ID, "Case",
                                         125, &case_id));
  assert(!program_store::create_directory(program_store::ROOT_ID, "case",
                                          126, NULL));
  assert(program_store::move_rename(case_id, program_store::ROOT_ID, "case"));
  assert(strcmp(by_id(case_id).name, "case") == 0);
  static const char catalog_upper[] = "\312\340\362\340\353\356\343";
  static const char catalog_lower[] = "\352\340\362\340\353\356\343";
  static const char catalog_path[] = "/\352\340\362\340\353\356\343";
  assert(program_store::create_directory(program_store::ROOT_ID,
                                          catalog_upper, 126, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                           catalog_lower, 130, NULL));
  Entry unicode = {};
  assert(storage_path::resolve_entry(program_store::ROOT_ID,
                                     catalog_path, unicode) ==
         storage_path::Status::OK);
  assert(unicode.id == 126);
  static const char fir_upper[] = "\250\353\352\340";
  static const char fir_lower[] = "\270\353\352\340";
  assert(program_store::create_directory(program_store::ROOT_ID,
                                          fir_upper, 130, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                           fir_lower, 131, NULL));

  u16 suffix_directory = 0;
  assert(program_store::create_directory(program_store::ROOT_ID, "demo.m61",
                                         127, &suffix_directory));

  const u8 value = 0x5A;
  assert(!program_store::write_file(program_store::ROOT_ID, 128,
                                    ProgramType::MK61, "demo", &value,
                                    1, NULL));
  assert(program_store::last_write_failure() ==
         program_store::WriteFailure::NAME_COLLISION);
  assert(program_store::last_write_failure_detail() ==
         program_store::WriteFailureDetail::COLLISION);
  assert(!program_store::write_file(program_store::ROOT_ID, 123,
                                    ProgramType::TEXT, "collision", &value,
                                    1, NULL));
  assert(program_store::last_write_failure() ==
         program_store::WriteFailure::PREFERRED_ID);
  assert(program_store::last_write_failure_detail() ==
         program_store::WriteFailureDetail::NONE);
  assert(program_store::write_file(program_store::ROOT_ID, 128,
                                   ProgramType::TEXT, "Report", &value,
                                   1, NULL));
  assert(!program_store::create_directory(program_store::ROOT_ID,
                                           "report.txt", 129, NULL));
  assert(program_store::write_file(program_store::ROOT_ID, 129,
                                   ProgramType::TEXT, ".hidden", &value,
                                   1, &id));
  assert(id == 129);

  // A Cyrillic directory and a longer text-file basename beginning with the
  // same M8 bytes are distinct FAT-visible names.  This is also the exact
  // shape used by USB Disk's stale-transaction recovery qualification.
  static const char check_directory[] =
      "\317\360\356\342\345\360\352\340"; // Проверка
  static const char check_file[] =
      "\317\360\356\342\345\360\352\340-7623"; // Проверка-7623
  assert(program_store::create_directory(program_store::ROOT_ID,
                                          check_directory, 131, NULL));
  assert(program_store::write_file(program_store::ROOT_ID, 132,
                                   ProgramType::TEXT, check_file, &value,
                                   1, &id));
  assert(id == 132);
  assert(program_store::last_write_failure() ==
         program_store::WriteFailure::NONE);
  assert(program_store::last_write_failure_detail() ==
         program_store::WriteFailureDetail::NONE);
  assert(program_store::used_nodes() ==
         (u16) program_store::total_count());
}

static void test_directory_extents_are_persistent(void) {
  fresh(512U * 1024U);
  u16 directory = 0;
  assert(program_store::create_directory(program_store::ROOT_ID, "Many files", 800, &directory));
  u8 bytes[] = {2, 0, 11, 0, 12, 0, 13, 0};
  TestSource input = {bytes, sizeof(bytes)};
  const program_store::FileSource source = {&input, read_test_source};
  assert(program_store::set_directory_chain(directory, 4, source));
  assert(program_store::used_nodes() == 1);
  program_store::init();
  u16 count = 0;
  assert(program_store::fat_chain_count(directory, count) && count == 4);
  for(u16 i = 0; i < count; ++i) {
    u16 cluster = 0;
    assert(program_store::fat_chain_cluster(directory, i, cluster));
    assert(cluster == (u16) (bytes[i * 2U] | (bytes[i * 2U + 1U] << 8)));
  }
  assert(program_store::ensure_directory_chain(directory));
  assert(program_store::fat_chain_count(directory, count) && count == 1);
  assert(program_store::remove_id(directory) && program_store::used_nodes() == 0);
}

static void test_local_mutation_invalidates_only_an_unlocked_fat_stage(void) {
  fresh();
  u8 staged[512] = {};
  staged[0] = 0xA5;
  assert(program_store::vfat_stage_write(123, staged));
  assert(program_store::vfat_stage_count() == 1);

  static const u8 first[] = "first";
  assert(program_store::write_file(
      program_store::ROOT_ID, 30, ProgramType::TEXT,
      "first", first, sizeof(first) - 1U, nullptr));
  assert(program_store::vfat_stage_count() == 0);

  staged[0] = 0x5A;
  assert(program_store::vfat_stage_write(124, staged));
  assert(program_store::vfat_stage_lock());
  static const u8 during_recovery[] = "locked";
  assert(program_store::write_file(
      program_store::ROOT_ID, 31, ProgramType::TEXT,
      "locked", during_recovery, sizeof(during_recovery) - 1U, nullptr));
  assert(program_store::vfat_stage_count() == 1);
  program_store::vfat_stage_unlock();

  static const u8 after_recovery[] = "local";
  assert(program_store::write_file(
      program_store::ROOT_ID, 32, ProgramType::TEXT,
      "local", after_recovery, sizeof(after_recovery) - 1U, nullptr));
  assert(program_store::vfat_stage_count() == 0);
  assert(program_store::total_count() == 3);
}

static u16 directory_extent_count(u16 directory) {
  u16 count = 0;
  assert(program_store::fat_chain_count(directory, count));
  return count;
}

static u16 prepare_directory_trim_chain(void) {
  fresh(512U * 1024U);
  u16 directory = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "Trim", 700, &directory));
  u8 bytes[82];
  for(u16 i = 0; i < 41; ++i) { bytes[i * 2U] = (u8) (i + 2U); bytes[i * 2U + 1U] = 0; }
  TestSource input = {bytes, sizeof(bytes)};
  assert(program_store::set_directory_chain(directory, 41, {&input, read_test_source}));
  assert(directory_extent_count(directory) == 41 && program_store::used_nodes() == 1);
  return directory;
}

static void test_directory_extent_batch_trim_is_power_safe(void) {
  u16 directory = prepare_directory_trim_chain();
  SPIFlash::resetOperationCounts();
  assert(program_store::ensure_directory_chain(directory));
  const u32 operations = SPIFlash::mutationOperations();
  assert(operations > 0 && operations < 32);
  for(u32 cut = 0; cut <= operations; ++cut) {
    for(auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                     SPIFlash::Tear::Bits, SPIFlash::Tear::Complete}) {
      directory = prepare_directory_trim_chain();
      SPIFlash::resetOperationCounts();
      SPIFlash::tearAfterOperations((i32) cut, mode);
      const bool completed = program_store::ensure_directory_chain(directory);
      SPIFlash::clearFailure();
      program_store::init();
      assert(program_store::ready());
      const u16 count = directory_extent_count(directory);
      assert(count == 1 || count == 41);
      if(completed) assert(count == 1);
      assert(program_store::used_nodes() == 1);
      assert(program_store::ensure_directory_chain(directory));
      program_store::init();
      assert(directory_extent_count(directory) == 1);
    }
  }
}

static void test_directory_removal_batches_extents(void) {
  u16 directory = prepare_directory_trim_chain();
  SPIFlash::resetOperationCounts();
  assert(program_store::remove_id(directory));
  const u32 operations = SPIFlash::mutationOperations();
  assert(operations > 0 && operations < 32U);
  for(u32 cut = 0; cut <= operations; ++cut) {
    directory = prepare_directory_trim_chain();
    SPIFlash::resetOperationCounts();
    SPIFlash::failAfterOperations((i32) cut);
    const bool removed = program_store::remove_id(directory);
    SPIFlash::clearFailure();
    program_store::init();
    assert(program_store::ready());
    Entry entry = {};
    if(program_store::entry_by_id(directory, entry)) {
      assert(!removed && program_store::used_nodes() == 1);
      assert(directory_extent_count(directory) == 41);
      assert(program_store::remove_id(directory));
    }
    assert(program_store::total_count() == 0 && program_store::used_nodes() == 0);
  }
}

static void test_quota_grows_beyond_legacy_128(void) {
  fresh();
  assert(program_store::max_nodes() > 160);
  for(u16 i = 0; i < 160; i++) {
    char name[16];
    snprintf(name, sizeof(name), "F%03u", (unsigned) i);
    const u8 data = (u8) (' ' + i % 95U);
    assert(program_store::write(ProgramType::TEXT, name, &data, 1));
  }
  assert(program_store::total_count() == 160);
  program_store::init();
  assert(program_store::total_count() == 160);
  u8 value = 0;
  u16 len = 0;
  assert(program_store::read(ProgramType::TEXT, "F159", &value, 1, &len));
  assert(len == 1 && value == (u8) (' ' + 159U % 95U));
}

static void test_sequential_directory_walk_is_linear(void) {
  fresh(512U * 1024U);
  const u16 nodes = 192U;
  assert(program_store::max_nodes() == 1024U);
  for(u16 index = 0; index < nodes; index++) {
    char name[8];
    snprintf(name, sizeof(name), "D%03u", (unsigned) index);
    assert(program_store::create_directory(program_store::ROOT_ID, name,
                                           program_store::INVALID_ID, NULL));
  }

  program_store::init();
  assert(program_store::ready());
  SPIFlash::resetOperationCounts();
  assert(program_store::child_count(program_store::ROOT_ID) == nodes);
  for(u16 index = 0; index < nodes; index++) {
    Entry entry = {};
    assert(program_store::child(program_store::ROOT_ID, index, entry));
    assert(entry.kind == NodeKind::DIRECTORY);
  }

  // child() сохраняет следующего соседа между монотонно возрастающими индексами.
  // Этот бюджет выявляет случайный возврат к повторному сканированию начала
  // каталога для каждой записи (квадратичный ввод-вывод), оставляя запас на
  // границы кэша каталога и чтения для проверки записей и имён.
  assert(SPIFlash::readOperations() <= (u32) nodes * 3U + 64U);
  assert(SPIFlash::readBytes() <= (u64) nodes * 128U + 8192U);
}

static void test_root_dirent_quota_is_exact_and_atomic(void) {
  fresh();
  // Короткое имя Dnnn всё равно получает одну LFN и одну short-запись.
  const u16 directory_count = (u16) (
      (program_store::geometry().root_entries -
       storage_geometry::ROOT_SYSTEM_DIRENTS) / 2U);
  u16 first = program_store::INVALID_ID;
  for(u16 i = 0; i < directory_count; i++) {
    char name[8];
    snprintf(name, sizeof(name), "D%03u", (unsigned) i);
    u16 id = program_store::INVALID_ID;
    assert(program_store::create_directory(program_store::ROOT_ID, name,
                                           program_store::INVALID_ID, &id));
    if(i == 0) first = id;
  }
  assert(program_store::child_count(program_store::ROOT_ID) ==
         directory_count);
  assert(!program_store::create_directory(program_store::ROOT_ID, "overflow",
                                          program_store::INVALID_ID, NULL));

  u16 nested = program_store::INVALID_ID;
  assert(program_store::create_directory(first, "nested",
                                         program_store::INVALID_ID, &nested));
  assert(!program_store::move_rename(nested, program_store::ROOT_ID,
                                     "nested"));
  assert(by_id(nested).parent_id == first);

  const Entry original = by_id(first);
  assert(!program_store::move_rename(first, program_store::ROOT_ID,
      "1234567890123456789012345678901"));
  assert(strcmp(by_id(first).name, original.name) == 0);

  Entry removable = {};
  assert(program_store::child(program_store::ROOT_ID, 0, removable));
  if(removable.id == first) {
    assert(program_store::child(program_store::ROOT_ID, 1, removable));
  }
  assert(program_store::remove_id(removable.id));
  assert(program_store::move_rename(nested, program_store::ROOT_ID,
                                    "nested"));
  assert(by_id(nested).parent_id == program_store::ROOT_ID);
  assert(program_store::child_count(program_store::ROOT_ID) ==
         directory_count);

  program_store::init();
  assert(program_store::child_count(program_store::ROOT_ID) ==
         directory_count);
  assert(by_id(nested).parent_id == program_store::ROOT_ID);
}

static void test_corrupt_wal_tail_rolls_back_and_recovers(void) {
  fresh();
  assert(program_store::write(ProgramType::TEXT, "ALPHA",
                              (const u8*) "one", 3));
  assert(program_store::write(ProgramType::TEXT, "BETA",
                              (const u8*) "two", 3));
  SPIFlash::corrupt(program_store::test_catalog_wal_address(1), 'X');

  program_store::init();
  expect_text("ALPHA", "one");
  assert(!program_store::exists(ProgramType::TEXT, "BETA"));
  assert(program_store::write(ProgramType::TEXT, "GAMMA",
                              (const u8*) "three", 5));
  program_store::init();
  expect_text("ALPHA", "one");
  expect_text("GAMMA", "three");
}

static void test_corrupt_catalog_requires_explicit_format(void) {
  fresh();
  assert(program_store::mount_status() ==
         program_store::MountStatus::READY);
  assert(program_store::write(ProgramType::TEXT, "KEEP",
                              (const u8*) "valuable", 8));
  const u32 settings = program_store::settings_address();
  u8 marker[] = {0x52, 0x45, 0x50, 0x41, 0x49, 0x52};
  assert(flash.writeByteArray(settings + 64, marker, sizeof(marker)));

  SPIFlash::corrupt(program_store::test_catalog_root() * SPIFlash::SECTOR_SIZE + 5, 0x00);
  const u32 erases_before = SPIFlash::eraseCount();
  const u64 programmed_before = SPIFlash::programmedBytes();
  SPIFlash::resetOperationCounts();

  program_store::init();
  assert(!program_store::ready());
  assert(program_store::mount_status() ==
         program_store::MountStatus::REPAIR_REQUIRED);
  assert(SPIFlash::mutationOperations() == 0);
  assert(SPIFlash::eraseCount() == erases_before);
  assert(SPIFlash::programmedBytes() == programmed_before);
  assert(program_store::settings_address() == settings);
  assert(program_store::settings_size() != 0);
  u8 recovered[sizeof(marker)] = {};
  assert(flash.readByteArray(settings + 64, recovered, sizeof(recovered)));
  assert(memcmp(recovered, marker, sizeof(marker)) == 0);

  // Форматирование по-прежнему доступно, но только как явная разрушающая
  // операция. Она восстанавливает том, сохраняя сектор настроек.
  assert(program_store::format());
  assert(program_store::ready());
  assert(program_store::mount_status() ==
         program_store::MountStatus::READY);
  assert(!program_store::exists(ProgramType::TEXT, "KEEP"));
  memset(recovered, 0, sizeof(recovered));
  assert(flash.readByteArray(settings + 64, recovered, sizeof(recovered)));
  assert(memcmp(recovered, marker, sizeof(marker)) == 0);
}

static void prepare_checkpoint_boundary(void) {
  fresh(256U * 1024U);
  for(u8 index = 0; index < 32; index++) {
    char name[8];
    snprintf(name, sizeof(name), "CP%02u", index);
    const u8 value = (u8) ('A' + index);
    assert(program_store::write(ProgramType::TEXT, name, &value, 1));
  }
  for(u8 pad = 0; program_store::test_catalog_wal_records() <
                    program_store::test_catalog_wal_capacity(); ++pad) {
    char name[16];
    snprintf(name, sizeof(name), "CP-PAD%02u", pad);
    assert(program_store::create_directory(program_store::ROOT_ID, name,
                                            program_store::INVALID_ID));
  }
}

static void verify_checkpoint_prefix(void) {
  for(u8 index = 0; index < 32; index++) {
    char name[8];
    snprintf(name, sizeof(name), "CP%02u", index);
    u8 value = 0xFF;
    u16 len = 0;
    assert(program_store::read(ProgramType::TEXT, name, &value, 1, &len));
    assert(len == 1 && value == (u8) ('A' + index));
  }
}

static void test_checkpoint_power_cuts_are_atomic(void) {
  static const u8 value = (u8) ('A' + 32);
  prepare_checkpoint_boundary();
  SPIFlash::resetOperationCounts();
  assert(program_store::write(ProgramType::TEXT, "CP32", &value, 1));
  const u32 operation_count = SPIFlash::mutationOperations();
  // One data append, a dirty-page checkpoint and one WAL append.
  assert(operation_count >= 8 && operation_count <= 32);

  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                        SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u32 cut = 0; cut <= operation_count; cut++) {
    prepare_checkpoint_boundary();
    SPIFlash::resetOperationCounts();
    SPIFlash::tearAfterOperations((i32) cut, mode);
    const bool committed =
        program_store::write(ProgramType::TEXT, "CP32", &value, 1);
    SPIFlash::clearFailure();

    program_store::init();
    assert(program_store::ready());
    verify_checkpoint_prefix();
    const bool visible = program_store::exists(ProgramType::TEXT, "CP32");
    if(committed) assert(visible);

    // Любая прерванная целевая страница должна допускать повторное использование;
    // осиротевшая запись данных не должна портить старый хвост текущего сектора.
    assert(program_store::write(ProgramType::TEXT, "CP32", &value, 1));
    assert(program_store::write(ProgramType::TEXT, "AFTER-CP",
                                (const u8*) "ok", 2));
    program_store::init();
    assert(program_store::ready());
    verify_checkpoint_prefix();
    u8 recovered = 0;
    u16 len = 0;
    assert(program_store::read(ProgramType::TEXT, "CP32", &recovered,
                               1, &len));
    assert(len == 1 && recovered == value);
    expect_text("AFTER-CP", "ok");
  }
}

static void test_power_cuts_are_atomic_and_retryable(void) {
  static const u8 old_data[] = {'o', 'l', 'd'};
  static const u8 new_data[] = {'n', 'e', 'w'};
  for(i32 cut = 0; cut < 12; cut++) {
    fresh();
    assert(program_store::write(ProgramType::TEXT, "ATOMIC", old_data,
                                sizeof(old_data)));
    SPIFlash::failAfterOperations(cut);
    const bool committed = program_store::write(ProgramType::TEXT, "ATOMIC",
                                                new_data, sizeof(new_data));
    SPIFlash::clearFailure();

    // Неудачная транзакция не должна портить текущую ячейку WAL.
    assert(program_store::write(ProgramType::TEXT, "AFTER",
                                (const u8*) "ok", 2));
    program_store::init();
    u8 recovered[sizeof(old_data)] = {};
    u16 len = 0;
    assert(program_store::read(ProgramType::TEXT, "ATOMIC", recovered,
                               sizeof(recovered), &len));
    assert(len == sizeof(recovered));
    const bool is_old = memcmp(recovered, old_data, sizeof(recovered)) == 0;
    const bool is_new = memcmp(recovered, new_data, sizeof(recovered)) == 0;
    assert(is_old || is_new);
    if(committed) assert(is_new);
    expect_text("AFTER", "ok");
  }
}

static void test_gc_preserves_live_records(void) {
  fresh(256U * 1024U);
  u8 keep[program_store::MAX_MK61_TEXT_SIZE];
  u8 churn[program_store::MAX_MK61_TEXT_SIZE];
  memset(keep, 0xA5, sizeof(keep));
  memset(churn, 0x3C, sizeof(churn));
  assert(program_store::write(ProgramType::FOCAL, "KEEP", keep,
                              sizeof(keep)));
  for(u16 generation = 0; generation < 180; generation++) {
    churn[0] = (u8) ('A' + generation % 26U);
    churn[1] = (u8) ('0' + (generation / 26U) % 10U);
    assert(program_store::write_from_usb(ProgramType::TEXT, "CHURN", churn,
                                         sizeof(churn)));
  }
  program_store::init();
  u8 recovered[program_store::MAX_MK61_TEXT_SIZE] = {};
  u16 len = 0;
  assert(program_store::read(ProgramType::FOCAL, "KEEP", recovered,
                             sizeof(recovered), &len));
  assert(len == sizeof(keep) && memcmp(recovered, keep, sizeof(keep)) == 0);
  assert(program_store::read(ProgramType::TEXT, "CHURN", recovered,
                             sizeof(recovered), &len));
  assert(len == sizeof(churn) && memcmp(recovered, churn, sizeof(churn)) == 0);
}

static void gc_name(u8 index, char* out, usize capacity) {
  snprintf(out, capacity, "GC%02u", index);
}

static void fill_bytes(u8* data, u8 value) {
  u32 state = 0x9E3779B9UL ^ ((u32) value * 0x01010101UL);
  for(u16 index = 0; index < program_store::MAX_MK61_TEXT_SIZE; index++) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    data[index] = (u8) (' ' + state % 95U);
  }
}

static u8 gc_fixture_files(void) {
  return (u8) ((program_store::geometry().data_sector_count - 2U) * 2U);
}

static void test_compressed_rename_survives_source_sector_gc(void) {
  static u8 packed[1400];
  u8 data[program_store::MAX_MK61_TEXT_SIZE];
  for(u16 index = 0; index < sizeof(packed); index++) {
    packed[index] = (u8) (
        "rename-zx0-gc-source\n"[index % 21U]);
  }

  fresh(128U * 1024U);
  assert(program_store::max_nodes() == 256U);
  u16 packed_id = program_store::INVALID_ID;
  for(u8 index = 0; index < gc_fixture_files(); index++) {
    char name[8];
    gc_name(index, name, sizeof(name));
    if(index == 1) {
      assert(program_store::write_file(
          program_store::ROOT_ID, program_store::INVALID_ID,
          ProgramType::TEXT, name, packed, sizeof(packed), &packed_id));
    } else {
      fill_bytes(data, index);
      assert(program_store::write(ProgramType::TEXT, name, data,
                                  sizeof(data)));
    }
  }

  u16 stored_len = 0;
  bool large = true;
  bool zx0 = false;
  assert(program_store::test_file_storage_info(
      packed_id, stored_len, large, zx0));
  assert(zx0 && !large && stored_len < sizeof(packed));

  // GC00 и GC02 освобождают почти весь первый сектор, оставляя в нём только
  // сжатый GC01. Следующие обновления заполняют последний обычный сектор так,
  // что rename уже не помещается и GC выбирает именно сектор исходной записи.
  fill_bytes(data, 0xA0U);
  assert(program_store::write(ProgramType::TEXT, "GC00", data,
                              sizeof(data)));
  fill_bytes(data, 0xA2U);
  assert(program_store::write(ProgramType::TEXT, "GC02", data,
                              sizeof(data)));
  fill_bytes(data, 0xA4U);
  assert(program_store::write(ProgramType::TEXT, "GC04", data,
                              sizeof(data)));
  fill_bytes(data, 0xA6U);
  assert(program_store::write(ProgramType::TEXT, "GC06", data, 930));

  u32 source_sector = 0;
  u16 source_record_len = 0;
  assert(program_store::test_file_record_location(
      packed_id, source_sector, source_record_len));
  const u32 source_erases = SPIFlash::sectorEraseCount(source_sector);
  assert(program_store::move_rename(
      packed_id, program_store::ROOT_ID, "GC01-renamed-zx0"));
  assert(SPIFlash::sectorEraseCount(source_sector) == source_erases);

  u32 renamed_sector = 0;
  u16 renamed_record_len = 0;
  assert(program_store::test_file_record_location(
      packed_id, renamed_sector, renamed_record_len));
  // C9 pins the source record until publication; allocation may append in
  // its tail, and the source sector must stay intact during the copy.
  assert(renamed_sector >= program_store::geometry().data_first_sector);
  assert(renamed_record_len ==
         source_record_len + strlen("GC01-renamed-zx0") - strlen("GC01"));
  u16 renamed_stored_len = 0;
  assert(program_store::test_file_storage_info(
      packed_id, renamed_stored_len, large, zx0));
  assert(zx0 && !large && renamed_stored_len == stored_len);
  expect_text(packed_id, packed, sizeof(packed));

  program_store::init();
  assert(program_store::ready());
  Entry renamed = {};
  assert(program_store::entry_by_id(packed_id, renamed));
  assert(strcmp(renamed.name, "GC01-renamed-zx0") == 0);
  expect_text(packed_id, packed, sizeof(packed));
}

static void test_prepared_zx0_survives_gc_before_emit(void) {
  static u8 old_data[1400];
  static u8 new_data[1400];
  u8 data[program_store::MAX_MK61_TEXT_SIZE];
  for(u16 index = 0; index < sizeof(old_data); index++) {
    old_data[index] = (u8) (
        "prepared-zx0-before-gc-old\n"[index % 27U]);
  }
  u32 state = 0xC5A55A3CUL;
  for(u16 index = 0; index < 200; index++) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    new_data[index] = (u8) (' ' + state % 95U);
  }
  for(u16 index = 200; index < sizeof(new_data); index++) {
    new_data[index] = new_data[index % 200U];
  }

  fresh(128U * 1024U);
  u16 packed_id = program_store::INVALID_ID;
  for(u8 index = 0; index < gc_fixture_files(); index++) {
    char name[8];
    gc_name(index, name, sizeof(name));
    if(index == 1) {
      assert(program_store::write_file(
          program_store::ROOT_ID, program_store::INVALID_ID,
          ProgramType::TEXT, name, old_data, sizeof(old_data), &packed_id));
    } else {
      fill_bytes(data, index);
      assert(program_store::write(ProgramType::TEXT, name, data,
                                  sizeof(data)));
    }
  }

  fill_bytes(data, 0xA0U);
  assert(program_store::write(ProgramType::TEXT, "GC00", data,
                              sizeof(data)));
  fill_bytes(data, 0xA2U);
  assert(program_store::write(ProgramType::TEXT, "GC02", data,
                              sizeof(data)));
  fill_bytes(data, 0xA4U);
  assert(program_store::write(ProgramType::TEXT, "GC04", data,
                              sizeof(data)));
  fill_bytes(data, 0xA6U);
  assert(program_store::write(ProgramType::TEXT, "GC06", data, 930));

  for(u8 pad = 0; program_store::test_current_record_space() >= 128U; ++pad) {
    assert(pad < 64);
    fill_bytes(data, (u8) (0xC0U + pad));
    assert(program_store::write(ProgramType::TEXT, "GC06", data, 96));
  }
  const u32 erases_before = SPIFlash::eraseCount();
  assert(program_store::write_file(
      program_store::ROOT_ID, packed_id, ProgramType::TEXT,
      "GC01", new_data, sizeof(new_data), &packed_id));
  assert(SPIFlash::eraseCount() > erases_before);

  u16 stored_len = 0;
  bool large = true;
  bool zx0 = false;
  assert(program_store::test_file_storage_info(
      packed_id, stored_len, large, zx0));
  assert(zx0 && !large && stored_len < sizeof(new_data));
  expect_text(packed_id, new_data, sizeof(new_data));

  program_store::init();
  assert(program_store::ready());
  expect_text(packed_id, new_data, sizeof(new_data));
}

static void prepare_gc_boundary(void) {
  fresh(128U * 1024U);
  assert(program_store::max_nodes() == 256U);
  u8 data[program_store::MAX_MK61_TEXT_SIZE];
  for(u8 index = 0; index < gc_fixture_files(); index++) {
    char name[8];
    gc_name(index, name, sizeof(name));
    fill_bytes(data, index);
    assert(program_store::write(ProgramType::TEXT, name, data,
                                sizeof(data)));
  }

  // Два обновления занимают единственный обычный запасной сектор. Их устаревшие
  // версии остаются в разных секторах рядом с другими живыми файлами, поэтому
  // следующее обновление максимального размера не может освободить полностью
  // мёртвый сектор и должно перенести живую запись через отдельный резерв GC.
  fill_bytes(data, 0xA0U);
  assert(program_store::write(ProgramType::TEXT, "GC00", data,
                              sizeof(data)));
  fill_bytes(data, 0xA2U);
  assert(program_store::write(ProgramType::TEXT, "GC02", data,
                              sizeof(data)));
}

static void verify_gc_files(bool gc04_may_be_new) {
  u8 data[program_store::MAX_MK61_TEXT_SIZE];
  u8 expected_data[program_store::MAX_MK61_TEXT_SIZE];
  for(u8 index = 0; index < gc_fixture_files(); index++) {
    char name[8];
    gc_name(index, name, sizeof(name));
    memset(data, 0, sizeof(data));
    u16 len = 0;
    assert(program_store::read(ProgramType::TEXT, name, data,
                               sizeof(data), &len));
    assert(len == sizeof(data));
    u8 seed = index;
    if(index == 0) seed = 0xA0U;
    if(index == 2) seed = 0xA2U;
    fill_bytes(expected_data, seed);
    if(index == 4 && gc04_may_be_new &&
       memcmp(data, expected_data, sizeof(data)) != 0) {
      fill_bytes(expected_data, 0xA4U);
    }
    assert(memcmp(data, expected_data, sizeof(data)) == 0);
  }
}

static void test_gc_power_cuts_are_atomic_and_recoverable(void) {
  u8 replacement[program_store::MAX_MK61_TEXT_SIZE];
  fill_bytes(replacement, 0xA4U);

  prepare_gc_boundary();
  const storage_geometry::Geometry geometry = program_store::geometry();
  SPIFlash::resetOperationCounts();
  const u32 erases_before = SPIFlash::eraseCount();
  assert(program_store::write(ProgramType::TEXT, "GC04", replacement,
                              sizeof(replacement)));
  const u32 operation_count = SPIFlash::mutationOperations();
  assert(operation_count >= 24U && operation_count <= 128U);
  assert(SPIFlash::eraseCount() - erases_before <=
         geometry.catalog_bank_sectors + 3U);

  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                        SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u32 cut = 0; cut <= operation_count; cut++) {
    prepare_gc_boundary();
    SPIFlash::resetOperationCounts();
    SPIFlash::tearAfterOperations((i32) cut, mode);
    const bool committed = program_store::write(
        ProgramType::TEXT, "GC04", replacement, sizeof(replacement));
    SPIFlash::clearFailure();

    program_store::init();
    assert(program_store::ready());
    verify_gc_files(true);
    if(committed) {
      u8 first = 0;
      u16 len = 0;
      assert(program_store::read_range(ProgramType::TEXT, "GC04", 0,
                                       &first, 1, &len));
      assert(len == 1 && first == replacement[0]);
    }

    assert(program_store::write(ProgramType::TEXT, "GC04", replacement,
                                sizeof(replacement)));
    program_store::init();
    assert(program_store::ready());
    verify_gc_files(true);
    u8 first = 0;
    u16 len = 0;
    assert(program_store::read_range(ProgramType::TEXT, "GC04", 0,
                                     &first, 1, &len));
    assert(len == 1 && first == replacement[0]);
  }
}

static void test_stage_journal_survives_reboot_and_churn(void) {
  fresh();
  u8 pinned[512];
  u8 changing[512];
  memset(pinned, 0xA5, sizeof(pinned));
  assert(program_store::vfat_stage_write(0x12345, pinned));
  for(u16 generation = 0; generation < 1200; generation++) {
    memset(changing, (u8) generation, sizeof(changing));
    assert(program_store::vfat_stage_write(77, changing));
  }
  program_store::init();
  u8 recovered[512] = {};
  assert(program_store::vfat_stage_read(0x12345, recovered));
  assert(memcmp(recovered, pinned, sizeof(pinned)) == 0);
  assert(program_store::vfat_stage_read(77, recovered));
  assert(recovered[0] == (u8) 1199);
  u32 keys[2] = {};
  u16 key_count = 0;
  assert(program_store::vfat_stage_snapshot(keys, 2, key_count));
  assert(key_count == 2);
  assert((keys[0] == 0x12345 && keys[1] == 77) ||
         (keys[0] == 77 && keys[1] == 0x12345));
  key_count = 0;
  assert(!program_store::vfat_stage_snapshot(keys, 1, key_count));
  assert(key_count == 0);
  program_store::vfat_stage_forget(77, 1);
  program_store::init();
  assert(!program_store::vfat_stage_exists(77));
}

static void test_stage_overlay_lock_and_terminal_narrowing(void) {
  fresh();
  static constexpr u32 TERMINAL_FIRST =
      program_store::VFAT_STAGE_KEY_MAX - 127U;
  u8 terminal_data[program_store::VFAT_STAGE_BLOCK_SIZE];
  u8 unrelated_data[program_store::VFAT_STAGE_BLOCK_SIZE];
  u8 recovered[program_store::VFAT_STAGE_BLOCK_SIZE];
  memset(terminal_data, 0x4D, sizeof(terminal_data));
  memset(unrelated_data, 0xA6, sizeof(unrelated_data));

  assert(program_store::vfat_stage_lock());
  assert(program_store::vfat_stage_write(TERMINAL_FIRST, terminal_data));
  assert(program_store::vfat_stage_write(1234, unrelated_data));

  // Полный USB-сеанс не отдаёт исполняемое окно модулю.
  shared_memory::Lease blocked_module(
      shared_memory::Arena::OVERLAY,
      shared_memory::Owner::LOADABLE_MODULE, 1024);
  assert(!blocked_module.ok());

  // Перед APP validation терминалу нужны только его блоки. Малый индекс живёт
  // в workspace, поэтому модуль получает всё 20-КиБ окно без потери staging.
  alignas(4) u32 terminal_index[2] = {};
  assert(program_store::vfat_stage_narrow(
      TERMINAL_FIRST, 2, terminal_index, 2));
  shared_memory::Lease module(
      shared_memory::Arena::OVERLAY,
      shared_memory::Owner::LOADABLE_MODULE, 1024);
  assert(module.ok());
  assert(program_store::vfat_stage_read(TERMINAL_FIRST, recovered));
  assert(memcmp(recovered, terminal_data, sizeof(recovered)) == 0);
  assert(!program_store::vfat_stage_exists(1234));
  program_store::vfat_stage_forget(TERMINAL_FIRST, 2);
  program_store::vfat_stage_unlock();
  module.reset();

  // Сужение не удаляет чужие записи из persistent journal: полный индекс
  // следующего сеанса восстанавливает их сканированием C5.
  program_store::init();
  assert(!program_store::vfat_stage_exists(TERMINAL_FIRST));
  assert(program_store::vfat_stage_read(1234, recovered));
  assert(memcmp(recovered, unrelated_data, sizeof(recovered)) == 0);
}

static void test_app_reclaims_only_an_idle_stage_cache(void) {
  using namespace shared_memory;
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    fresh(capacity);
    assert(program_store::vfat_stage_release_cache());
    const usize gap = shared_memory::capacity(Arena::OVERLAY) - 21728;
    assert(adjust_heap((i32) gap) != nullptr);
    u8 data[512], recovered[512];
    for(u16 block = 0; block < 64; ++block) {
      memset(data, (u8) block, sizeof(data));
      assert(program_store::vfat_stage_write(1000U + block, data));
    }
    assert(program_store::vfat_stage_lock());
    // The shipped disk fits alongside even the largest stage index.
    assert(app_memory_test::acquire_app_memory({18624}) != nullptr);
    app_memory_test::g_app_cache.reset();
    // A live USB/terminal index is neither moved nor discarded by the loader.
    assert(app_memory_test::acquire_app_memory({APP_MAX_SIZE}) == nullptr);
    assert(!program_store::vfat_stage_release_cache());
    assert(program_store::vfat_stage_count() == 64);
    program_store::vfat_stage_unlock();
    SPIFlash::resetOperationCounts();
    const auto programmed = SPIFlash::programmedBytes();
    // This calls the real loader, not a duplicate of its retry policy.
    u8* const image = app_memory_test::acquire_app_memory({APP_MAX_SIZE});
    assert(image != nullptr);
    memset(image, 0xA5, APP_MAX_SIZE);
    assert(SPIFlash::readOperations() == 0);
    assert(SPIFlash::programmedBytes() == programmed);
    assert(!program_store::vfat_stage_read(1000, recovered));
    for(usize i = 0; i < APP_MAX_SIZE; ++i) assert(image[i] == 0xA5);
    app_memory_test::g_app_cache.reset();
    // Evicting the RAM cache must preserve even acknowledged journal writes.
    for(u16 block = 0; block < 64; ++block) {
      assert(program_store::vfat_stage_read(1000U + block, recovered));
      for(u8 byte : recovered) assert(byte == (u8) block);
    }
    assert(program_store::vfat_stage_release_cache());
    Lease other(Arena::OVERLAY, Owner::LOADABLE_MODULE, 2048);
    assert(other.ok());
    memset(other.data(), 0x39, other.size());
    assert(app_memory_test::acquire_app_memory({APP_MAX_SIZE}) == nullptr);
    assert(other.ok());
    for(usize i = 0; i < other.size(); ++i) assert(other.data()[i] == 0x39);
    other.reset();
    assert(adjust_heap(-(i32) gap) != nullptr);
    assert(validate_invariants());
  }
  puts("APP stage cache: real loader, live lock, idle reclaim, journal recovery PASS");
}

static void test_local_write_with_evicted_empty_stage_cache(void) {
  using namespace shared_memory;
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    fresh(capacity);
    assert(program_store::vfat_stage_release_cache());
    Lease display(Arena::OVERLAY, Owner::USB_SCREEN,
                  shared_memory::capacity(Arena::OVERLAY));
    assert(display.ok());
    memset(display.data(), 0x39, display.size());
    const u8 value[] = {'4', '2'};
    u16 id = program_store::INVALID_ID;
    assert(program_store::write_file(program_store::ROOT_ID, id,
        ProgramType::TEXT, "saved", value, sizeof(value), &id));
    u8 recovered[512]; u16 size = 0;
    assert(program_store::read_id(id, recovered, sizeof(recovered), &size));
    assert(size == sizeof(value) && memcmp(recovered, value, size) == 0);
    assert(program_store::remove_id(id));
    for(usize i = 0; i < display.size(); ++i) assert(display.data()[i] == 0x39);
    // Remounting invalidates that knowledge until the journal is recovered.
    program_store::init();
    assert(program_store::ready());
    assert(!program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::TEXT, "unknown", value,
        sizeof(value)));
    display.reset();

    // An evicted index with acknowledged writes must still be recovered.
    memset(recovered, 0x61, sizeof(recovered));
    assert(program_store::vfat_stage_write(1234, recovered));
    assert(program_store::vfat_stage_release_cache());
    assert(display.acquire(Arena::OVERLAY, Owner::USB_SCREEN,
                           shared_memory::capacity(Arena::OVERLAY)));
    assert(!program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::TEXT, "blocked", value,
        sizeof(value)));
    display.reset();
    u8 staged[512];
    assert(program_store::vfat_stage_read(1234, staged));
    assert(memcmp(recovered, staged, sizeof(staged)) == 0);
  }
  puts("Local C6 writes: evicted empty stage cache and occupied overlay PASS");
}

static void test_stage_indexes_large_unique_write_burst(void) {
  fresh();
  static constexpr u16 BLOCKS = 441;
  u8 data[512];
  u8 recovered[512];

  // macOS может выполнить сотни отдельных записей метаданных и данных до первого
  // SYNCHRONIZE CACHE. Каждый живой блок, включая границы секторов стирания,
  // должен пережить восстановление промежуточного журнала во flash.
  for(u16 block = 0; block < BLOCKS; block++) {
    for(u16 byte = 0; byte < sizeof(data); byte++) {
      data[byte] = (u8) (block * 37U + byte);
    }
    assert(program_store::vfat_stage_write(0x20000UL + block, data));
  }
  assert(program_store::vfat_stage_count() == BLOCKS);
  memset(data, 0xA5, sizeof(data));
  assert(!program_store::vfat_stage_write(0x30000UL, data));
  // The full index must still update acknowledged data and compact safely.
  for(u8 round = 0; round < 24; ++round) {
    assert(program_store::vfat_stage_write(0x20000UL, data));
    assert(program_store::vfat_stage_count() == BLOCKS);
  }

  program_store::init();
  assert(program_store::vfat_stage_count() == BLOCKS);
  for(u16 block = 0; block < BLOCKS; block++) {
    memset(recovered, 0, sizeof(recovered));
    assert(program_store::vfat_stage_read(0x20000UL + block, recovered));
    for(u16 byte = 0; byte < sizeof(recovered); byte++) {
      assert(recovered[byte] == (block == 0 ? 0xA5 : (u8) (block * 37U + byte)));
    }
  }
}

static u16 borrowed_stage_sector_count(void) {
  const storage_geometry::Geometry& geometry = program_store::geometry();
  u16 count = 0;
  u8 header[16];
  for(u32 sector = geometry.data_first_sector;
      sector < geometry.data_first_sector + geometry.data_sector_count;
      sector++) {
    assert(flash.readByteArray(sector * SPIFlash::SECTOR_SIZE,
                               header, sizeof(header)));
    if(memcmp(header, "C9S0", 4) == 0 && header[5] == 0x7F) count++;
  }
  return count;
}

static void test_stage_borrow_preserves_mapping_only_sector(void) {
  fresh(512U * 1024U);
  u16 directory = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "Keep",
                                         program_store::INVALID_ID, &directory));
  const auto& geometry = program_store::geometry();
  // GC may separate a name/data record from its immutable chain. Put the
  // chain alone in the highest free data sector, where staging borrows first.
  u32 target = geometry.data_first_sector + geometry.data_sector_count;
  while(target > geometry.data_first_sector &&
        !program_store::test_relocate_fat_chain(directory, --target)) {}
  assert(target > geometry.data_first_sector);
  u16 before = 0;
  assert(program_store::fat_chain_cluster(directory, 0, before));
  u8 sector[512] = {};
  for(u16 index = 0; index < 160; ++index) {
    sector[0] = (u8) index;
    assert(program_store::vfat_stage_write(1000U + index, sector));
  }
  assert(borrowed_stage_sector_count() != 0);
  program_store::init();
  assert(program_store::ready());
  u16 count = 0, after = 0;
  assert(program_store::fat_chain_count(directory, count) && count == 1);
  assert(program_store::fat_chain_cluster(directory, 0, after) && after == before);
}

static void test_small_stage_borrows_free_data_sectors(void) {
  fresh(512U * 1024U);
  static const u8 saved[] = {'s', 'a', 'f', 'e'};
  u16 saved_id = program_store::INVALID_ID;
  assert(program_store::write_file(program_store::ROOT_ID, 10,
                                   ProgramType::TEXT, "saved", saved,
                                   sizeof(saved), &saved_id));

  static constexpr u16 BLOCKS = 300;
  static constexpr u32 HIGH_KEY =
      program_store::VFAT_STAGE_KEY_MAX - 127U;
  u8 data[512] = {};
  for(u16 index = 0; index < BLOCKS; index++) {
    memset(data, (u8) index, sizeof(data));
    data[0] = (u8) (index >> 8);
    const u32 key = index + 1U == BLOCKS ? HIGH_KEY : 1000U + index;
    assert(program_store::vfat_stage_write(key, data));
  }
  assert(program_store::vfat_stage_count() == BLOCKS);
  assert(borrowed_stage_sector_count() > 0);

  // The C6 allocator must not erase borrowed sectors while saving files.
  assert(program_store::vfat_stage_lock());
  for(u8 index = 0; index < 12; index++) {
    char name[] = "new00";
    name[3] = (char) ('0' + index / 10);
    name[4] = (char) ('0' + index % 10);
    assert(program_store::write_file(program_store::ROOT_ID,
                                     (u16) (20 + index), ProgramType::TEXT,
                                     name, saved, sizeof(saved)));
  }
  program_store::vfat_stage_unlock();
  program_store::init();
  assert(program_store::ready());
  assert(program_store::vfat_stage_count() == BLOCKS);
  expect_text(saved_id, saved, sizeof(saved));
  for(u16 index = 0; index < BLOCKS; index++) {
    const u32 key = index + 1U == BLOCKS ? HIGH_KEY : 1000U + index;
    assert(program_store::vfat_stage_read(key, data));
    assert(data[0] == (u8) (index >> 8));
    assert(data[1] == (u8) index);
  }
  assert(program_store::vfat_stage_discard_all());
  assert(borrowed_stage_sector_count() == 0);
  program_store::init();
  assert(program_store::vfat_stage_count() == 0);
  expect_text(saved_id, saved, sizeof(saved));
}

static void test_small_stage_borrow_power_cuts(void) {
  u8 data[512] = {};
  for(i32 cut = 0; cut < 8; cut++) {
    fresh(512U * 1024U);
    for(u16 index = 0; index < 112; index++) {
      data[0] = (u8) index;
      assert(program_store::vfat_stage_write(2000U + index, data));
    }
    SPIFlash::failAfterOperations(cut);
    data[0] = 0xEE;
    const bool committed = program_store::vfat_stage_write(3000, data);
    SPIFlash::clearFailure();
    program_store::init();
    assert(program_store::ready());
    for(u16 index = 0; index < 112; index++) {
      assert(program_store::vfat_stage_read(2000U + index, data));
      assert(data[0] == (u8) index);
    }
    const bool visible = program_store::vfat_stage_read(3000, data);
    if(committed) assert(visible && data[0] == 0xEE);
    data[0] = 0xEE;
    assert(program_store::vfat_stage_write(3000, data));
    program_store::init();
    assert(program_store::vfat_stage_read(3000, data));
    assert(data[0] == 0xEE);
  }
}

static void test_small_stage_reports_full_without_losing_data(void) {
  fresh(512U * 1024U);
  const auto& geometry = program_store::geometry();
  const u16 maximum = (u16) ((geometry.stage_sector_count - 1U +
      geometry.data_sector_count - storage_geometry::STAGE_MIN_FREE_DATA_SECTORS) * 7U);
  u16 BLOCKS = 0;
  u8 data[512] = {};
  for(; BLOCKS < 640; ++BLOCKS) {
    data[0] = (u8) BLOCKS;
    data[1] = (u8) (BLOCKS >> 8);
    if(!program_store::vfat_stage_write(4000U + BLOCKS, data)) break;
  }
  assert(BLOCKS >= maximum - 7U && BLOCKS <= maximum);
  assert(program_store::vfat_stage_count() == BLOCKS);
  printf("C9 staging physical bound: %u sectors\n", BLOCKS);
  assert(borrowed_stage_sector_count() > 0);
  assert(!program_store::vfat_stage_write(4000U + BLOCKS, data));
  program_store::init();
  assert(program_store::ready());
  assert(program_store::vfat_stage_count() == BLOCKS);
  for(u16 index = 0; index < BLOCKS; index++) {
    assert(program_store::vfat_stage_read(4000U + index, data));
    assert(data[0] == (u8) index);
    assert(data[1] == (u8) (index >> 8));
  }
  assert(program_store::vfat_stage_discard_all());
  assert(borrowed_stage_sector_count() == 0);
}

static void test_stage_power_cut_keeps_previous_value(void) {
  u8 old_data[512];
  u8 new_data[512];
  memset(old_data, 0x11, sizeof(old_data));
  memset(new_data, 0xEE, sizeof(new_data));
  for(i32 cut = 0; cut < 7; cut++) {
    fresh();
    assert(program_store::vfat_stage_write(19, old_data));
    SPIFlash::failAfterOperations(cut);
    const bool committed = program_store::vfat_stage_write(19, new_data);
    SPIFlash::clearFailure();
    program_store::init();
    u8 recovered[512] = {};
    assert(program_store::vfat_stage_read(19, recovered));
    const bool old_value = memcmp(recovered, old_data, sizeof(recovered)) == 0;
    const bool new_value = memcmp(recovered, new_data, sizeof(recovered)) == 0;
    assert(old_value || new_value);
    if(committed) assert(new_value);
  }
}

static void test_stage_compacts_when_every_normal_sector_is_live(void) {
  fresh();
  assert(program_store::geometry().stage_sector_count ==
         storage_geometry::STAGE_TARGET_SECTORS);
  const u8 normal_sectors =
      (u8) (program_store::geometry().stage_sector_count - 1);
  u8 data[512];
  memset(data, 0, sizeof(data));
  data[0] = 0;
  assert(program_store::vfat_stage_write(1000, data));
  for(u8 fill = 0; fill < 6; fill++) {
    data[0] = fill;
    assert(program_store::vfat_stage_write(1, data));
  }
  for(u8 sector = 1; sector < normal_sectors; sector++) {
    data[0] = sector;
    assert(program_store::vfat_stage_write(1, data));
    assert(program_store::vfat_stage_write(1000U + sector, data));
    for(u8 fill = 0; fill < 5; fill++) {
      data[0] = (u8) (sector + fill);
      assert(program_store::vfat_stage_write(1, data));
    }
  }

  memset(data, 0xEE, sizeof(data));
  assert(program_store::vfat_stage_write(9999, data));
  program_store::init();
  u8 recovered[512];
  for(u8 sector = 0; sector < normal_sectors; sector++) {
    assert(program_store::vfat_stage_read(1000U + sector, recovered));
    assert(recovered[0] == sector);
  }
  assert(program_store::vfat_stage_read(9999, recovered));
  assert(recovered[0] == 0xEE);
}

static u16 prepare_stage_compaction_boundary(void) {
  fresh(512U * 1024U);
  const u16 normal_sectors =
      (u16) (program_store::geometry().stage_sector_count - 1U);
  assert(normal_sectors == 16U);
  u8 data[512] = {};

  data[0] = 0;
  assert(program_store::vfat_stage_write(1000, data));
  for(u8 fill = 0; fill < 6; fill++) {
    data[0] = fill;
    assert(program_store::vfat_stage_write(1, data));
  }
  for(u16 sector = 1; sector < normal_sectors; sector++) {
    data[0] = (u8) sector;
    assert(program_store::vfat_stage_write(1, data));
    assert(program_store::vfat_stage_write(1000U + sector, data));
    for(u8 fill = 0; fill < 5; fill++) {
      data[0] = (u8) (sector + fill);
      assert(program_store::vfat_stage_write(1, data));
    }
  }
  assert(program_store::vfat_stage_count() == normal_sectors + 1U);
  return normal_sectors;
}

static void verify_stage_pins(u16 normal_sectors) {
  u8 recovered[512];
  for(u16 sector = 0; sector < normal_sectors; sector++) {
    memset(recovered, 0, sizeof(recovered));
    assert(program_store::vfat_stage_read(1000U + sector, recovered));
    assert(recovered[0] == (u8) sector);
  }
}

static void test_stage_compaction_power_cuts_are_recoverable(void) {
  u8 final_data[512];
  memset(final_data, 0xEE, sizeof(final_data));

  const u16 normal_sectors = prepare_stage_compaction_boundary();
  SPIFlash::resetOperationCounts();
  const u32 erases_before = SPIFlash::eraseCount();
  assert(program_store::vfat_stage_write(9999, final_data));
  const u32 operation_count = SPIFlash::mutationOperations();
  assert(operation_count >= 8 && operation_count <= 20);
  assert(SPIFlash::eraseCount() - erases_before == 3U);

  for(u32 cut = 0; cut <= operation_count; cut++) {
    const u16 pins = prepare_stage_compaction_boundary();
    assert(pins == normal_sectors);
    SPIFlash::resetOperationCounts();
    SPIFlash::failAfterOperations((i32) cut);
    const bool committed = program_store::vfat_stage_write(9999, final_data);
    SPIFlash::clearFailure();

    program_store::init();
    assert(program_store::ready());
    verify_stage_pins(normal_sectors);
    u8 recovered[512] = {};
    const bool visible = program_store::vfat_stage_read(9999, recovered);
    if(committed) {
      assert(visible);
      assert(memcmp(recovered, final_data, sizeof(recovered)) == 0);
    }

    // Первая запись после перезагрузки завершает любое направление прерванного
    // уплотнения резервного сектора до добавления нового значения.
    assert(program_store::vfat_stage_write(9999, final_data));
    program_store::init();
    assert(program_store::ready());
    verify_stage_pins(normal_sectors);
    memset(recovered, 0, sizeof(recovered));
    assert(program_store::vfat_stage_read(9999, recovered));
    assert(memcmp(recovered, final_data, sizeof(recovered)) == 0);
  }
}

static void test_reformat_invalidates_stage_and_erases_it_lazily(void) {
  fresh();
  const storage_geometry::Geometry before = program_store::geometry();
  u8 old_data[512];
  memset(old_data, 0x5A, sizeof(old_data));
  assert(program_store::vfat_stage_write(77, old_data));
  const u32 stage_sector = before.stage_first_sector;
  const u32 erases_with_old_epoch = SPIFlash::sectorEraseCount(stage_sector);
  assert(erases_with_old_epoch != 0);

  assert(program_store::format());
  assert(program_store::vfat_stage_count() == 0);
  assert(!program_store::vfat_stage_exists(77));
  assert(SPIFlash::sectorEraseCount(stage_sector) == erases_with_old_epoch);

  u8 new_data[512];
  memset(new_data, 0xA5, sizeof(new_data));
  assert(program_store::vfat_stage_write(88, new_data));
  assert(SPIFlash::sectorEraseCount(stage_sector) ==
         erases_with_old_epoch + 1U);
  program_store::init();
  u8 recovered[512] = {};
  assert(program_store::vfat_stage_read(88, recovered));
  assert(memcmp(recovered, new_data, sizeof(recovered)) == 0);
}

static void test_reformat_discards_all_catalog_nodes(void) {
  fresh(512U * 1024U);
  u16 directory = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID,
                                         "old", 10, &directory));
  for(u16 id = 11; id < 31; id++) {
    char name[12]; snprintf(name, sizeof(name), "F%u", (unsigned) id);
    assert(program_store::write_file(directory, id, ProgramType::TEXT, name, nullptr, 0));
  }
  static const u8 payload[] = {'o', 'l', 'd'};
  assert(program_store::write_file(directory, 31, ProgramType::TEXT,
                                   "file", payload, sizeof(payload)));
  assert(program_store::used_nodes() == 22);

  assert(program_store::format());
  assert(program_store::total_count() == 0);
  assert(program_store::used_nodes() == 0);
  assert(program_store::child_count(program_store::ROOT_ID) == 0);
  Entry stale = {};
  assert(!program_store::entry_by_id(directory, stale));
  assert(!program_store::entry_by_id(31, stale));

  program_store::init();
  assert(program_store::ready());
  assert(program_store::total_count() == 0);
  assert(program_store::used_nodes() == 0);
  assert(program_store::write_file(program_store::ROOT_ID, 10,
                                   ProgramType::TEXT, "new", payload,
                                   sizeof(payload)));
  assert(program_store::used_nodes() == 1);
}

static void test_settings_reservation_and_capacity_mismatch(void) {
  fresh();
  const u32 settings = program_store::settings_address();
  assert(program_store::settings_size() == 4080);
  assert(flash.writeByte(settings, 0x5A));
  assert(program_store::format());
  assert(flash.readByte(settings) == 0x5A);
  assert(program_store::erase_settings());
  assert(flash.readByte(settings) == 0xFF);
  u8 guard[4] = {};
  assert(flash.readByteArray(settings + program_store::settings_size(),
                             guard, sizeof(guard)));
  assert(memcmp(guard, "C9SG", 4) == 0);
  program_store::init();
  assert(program_store::ready());

  assert(program_store::write(ProgramType::TEXT, "OLD", (const u8*) "x", 1));
  SPIFlash::setReportedCapacity(1024U * 1024U);
  program_store::init();
  assert(program_store::ready());
  // Изменившийся отчёт делает старый локатор недействительным, но не должен
  // обрезать то же физическое устройство объёмом два мегабайта.
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(!program_store::exists(ProgramType::TEXT, "OLD"));
}

static void test_geometry_migration_preserves_settings(void) {
  fresh();
  const u32 settings = program_store::settings_address();
  assert(flash.writeByte(settings, 0x5A));
  assert(program_store::write(ProgramType::TEXT, "OLD", (const u8*) "x", 1));

  // Имитируем локатор, записанный старым алгоритмом геометрии, сохраняя его
  // зафиксированное состояние, физическую ёмкость, идентификатор микросхемы
  // и допустимую CRC.
  for(u8 copy = 0; copy < storage_geometry::LOCATOR_SECTORS; copy++) {
    u8 locator[72];
    const u32 address = (u32) copy * SPIFlash::SECTOR_SIZE;
    assert(flash.readByteArray(address, locator, sizeof(locator)));
    put_le32(locator, 56, 1); // намеренно отличается от текущей геометрии
    put_le32(locator, 68, locator_crc(locator));
    assert(flash.eraseSector(address));
    assert(flash.writeByteArray(address, locator, sizeof(locator)));
  }

  program_store::init();
  assert(!program_store::ready());
  assert(program_store::mount_status() == program_store::MountStatus::FORMAT_REQUIRED);
  assert(program_store::format());
  assert(program_store::ready());
  assert(flash.readByte(settings) == 0x5A);
  assert(!program_store::exists(ProgramType::TEXT, "OLD"));
  assert(program_store::geometry().logical_sectors != 1);
}

static void test_counterfeit_capacity_is_measured_not_trusted(void) {
  SPIFlash::reset(2U * 1024U * 1024U);
  SPIFlash::setReportedCapacity(16U * 1024U * 1024U);
  program_store::init();
  assert(program_store::ready());
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(flash.getCapacity() == 2U * 1024U * 1024U);
  assert(program_store::write(ProgramType::TEXT, "KEEP",
                              (const u8*) "ok", 2));
  // Та же поддельная верхняя граница JEDEC/SFDP не должна вынуждать форматировать
  // при каждой загрузке после однократного измерения и записи реальной границы C6.
  program_store::init();
  assert(program_store::ready());
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(program_store::exists(ProgramType::TEXT, "KEEP"));
}

static void test_underreported_capacity_uses_the_whole_device(void) {
  SPIFlash::reset(2U * 1024U * 1024U);
  SPIFlash::setReportedCapacity(512U * 1024U);
  program_store::init();
  assert(program_store::ready());
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(program_store::write(ProgramType::TEXT, "KEEP",
                              (const u8*) "ok", 2));
  // Измеренный размер может правомерно превышать отчёт JEDEC/SFDP и должен
  // загружаться без ещё одной разрушающей проверки.
  program_store::init();
  assert(program_store::ready());
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(program_store::exists(ProgramType::TEXT, "KEEP"));
}

static void test_declared_geometry_change_forces_a_fresh_probe(void) {
  fresh(2U * 1024U * 1024U);
  assert(program_store::write(ProgramType::TEXT, "OLD",
                              (const u8*) "x", 1));
  // Изменившаяся верхняя граница JEDEC/SFDP считается заменой микросхемы,
  // даже если новая измеренная физическая граница случайно совпала.
  SPIFlash::setReportedCapacity(4U * 1024U * 1024U);
  program_store::init();
  assert(program_store::ready());
  assert(program_store::geometry().capacity_bytes == 2U * 1024U * 1024U);
  assert(!program_store::exists(ProgramType::TEXT, "OLD"));
}

static void test_c1_to_c4_layouts_format_once_with_bounded_erases(void) {
  static constexpr u32 CAPACITY = 16U * 1024U * 1024U;
  static constexpr u32 LEGACY_CATALOG_SECTOR = 100U;
  for(u8 version = 1; version <= 4; version++) {
    SPIFlash::reset(CAPACITY);
    u8 sector_header[] = {'S', '1', 0x7F, 0, 0, 0, 1};
    assert(flash.writeByteArray(0, sector_header, sizeof(sector_header)));
    u8 catalog_header[] = {
      'C', (u8) ('0' + version), 0x7F, 100, 0, 0, 0, 0, 0
    };
    assert(flash.writeByteArray(
        LEGACY_CATALOG_SECTOR * SPIFlash::SECTOR_SIZE,
        catalog_header, sizeof(catalog_header)));
    const u32 erases_before = SPIFlash::eraseCount();

    program_store::init();
    assert(program_store::ready());
    assert(program_store::geometry().capacity_bytes == CAPACITY);
    assert(program_store::total_count() == 0);
    u8 locator[4] = {};
    assert(flash.readByteArray(0, locator, sizeof(locator)));
    assert(memcmp(locator, "C9FS", 4) == 0);

    // Проверка физической ёмкости вместе с одним новым банком каталога, настройками
    // и двумя локаторами ограничена. Данные, второй банк COW и промежуточное USB-
    // хранилище привязаны к эпохе, поэтому не требуют упреждающего стирания.
    const u32 format_erases = SPIFlash::eraseCount() - erases_before;
    assert(format_erases <=
           (u32) program_store::geometry().catalog_bank_sectors + 16U);

    const u32 stable_erases = SPIFlash::eraseCount();
    const u64 stable_programmed = SPIFlash::programmedBytes();
    program_store::init();
    assert(program_store::ready());
    assert(SPIFlash::eraseCount() == stable_erases);
    assert(SPIFlash::programmedBytes() == stable_programmed);
  }
}

static void fill_app(u8* data, u16 size, u8 seed) {
  for(u16 index = 0; index < size; index++) {
    data[index] = (u8) (seed + index * 37U + (index >> 8));
  }
}

static void test_large_app_roundtrip_ranges_rename_and_reboot(void) {
  static u8 source[program_store::MAX_APP_FILE_SIZE];
  static u8 recovered[program_store::MAX_APP_FILE_SIZE];
  fill_app(source, sizeof(source), 0x31);
  const u32 capacities[] = {
    512U * 1024U,
    16U * 1024U * 1024U
  };
  for(u32 capacity : capacities) {
    fresh(capacity);
    u16 id = program_store::INVALID_ID;
    assert(program_store::write_file(
        program_store::ROOT_ID, 42, ProgramType::APP, "FOCAL",
        source, sizeof(source), &id));
    assert(id == 42);
    assert(program_store::count(ProgramType::APP) == 1);
    Entry app = by_id(id);
    assert(app.type == ProgramType::APP);
    assert(app.data_len == sizeof(source));
    assert(strcmp(program_store::file_extension(ProgramType::APP), "app") == 0);

    u16 clusters = 0;
    assert(program_store::fat_chain_count(id, clusters));
    const u32 cluster_size = (u32) program_store::geometry().sectors_per_cluster * 512U;
    assert(clusters == (sizeof(source) + cluster_size - 1U) / cluster_size);
    assert(program_store::used_nodes() == 1);
    assert(capacity != 512U * 1024U || clusters == 41);

    const u16 offsets[] = {0, 511, 4060, 4064, 4095, 8191, 20400};
    for(u16 offset : offsets) {
      u8 range[97] = {};
      const u16 wanted = (u16) ((sizeof(source) - offset < sizeof(range))
          ? sizeof(source) - offset : sizeof(range));
      u16 copied = 0;
      assert(program_store::read_range_id(id, offset, range, wanted, &copied));
      assert(copied == wanted);
      assert(memcmp(range, source + offset, wanted) == 0);
    }

    program_store::init();
    assert(program_store::ready());
    assert(program_store::move_rename(id, program_store::ROOT_ID,
                                      "FOCAL SYSTEM"));
    u16 length = 0;
    assert(program_store::read_id(id, recovered, sizeof(recovered), &length));
    assert(length == sizeof(source));
    assert(memcmp(recovered, source, sizeof(source)) == 0);

    program_store::init();
    assert(program_store::ready());
    app = by_id(id);
    assert(strcmp(app.name, "FOCAL SYSTEM") == 0);
    assert(program_store::remove_id(id));
    assert(program_store::count(ProgramType::APP) == 0);
  }
}

static void test_mk61_binary_roundtrip_quota_and_paths(void) {
  static u8 source[program_store::MAX_MK61_BINARY_SIZE];
  static u8 recovered[program_store::MAX_MK61_BINARY_SIZE];
  for(usize i=0;i<sizeof(source);++i) source[i]=(u8)i;
  assert(!program_store::text_content(ProgramType::MK61_BINARY));
  assert(!program_store::transparent_compression_enabled(ProgramType::MK61_BINARY));
  assert(strcmp(program_store::file_extension(ProgramType::MK61_BINARY),"bin")==0);
  assert(program_store::type_magic(ProgramType::MK61_BINARY)==program_store::TYPE_MAGIC_MK61_BINARY);
  ProgramType type;
  assert(program_store::type_from_magic(program_store::make_type_magic('M','3'),type));
  assert(type==ProgramType::MK61_BINARY);
  for(u32 capacity:{512U*1024U,16U*1024U*1024U}) {
    fresh(capacity);
    u16 dir=0,id=0;
    assert(program_store::create_directory(program_store::ROOT_ID,"Images",program_store::INVALID_ID,&dir));
    assert(program_store::write_file(dir,program_store::INVALID_ID,type,"demo",source,sizeof(source),&id));
    assert(program_store::count(type)==1);
    u16 stored=0; bool large=false,zx0=false;
    assert(program_store::test_file_storage_info(id,stored,large,zx0));
    assert(large && !zx0 && stored==sizeof(source));
    Entry entry={};
    assert(storage_path::resolve_file(dir,"demo.BIN",entry)==storage_path::Status::OK);
    assert(entry.id==id && entry.type==type);
    assert(storage_path::resolve_file(program_store::ROOT_ID,"Images/demo.bin",entry)==storage_path::Status::OK);
    assert(entry.id==id);
    for(u16 offset:{0,111,2047,4063,4095}) {
      u16 got=0; u8 part[112];
      assert(program_store::read_range_id(id,offset,part,sizeof(part),&got));
      const u16 expected=sizeof(source)-offset<sizeof(part) ? sizeof(source)-offset : sizeof(part);
      assert(got==expected && memcmp(part,source+offset,got)==0);
    }
    program_store::init();
    assert(program_store::ready() && program_store::move_rename(id,dir,"renamed"));
    u16 got=0;
    assert(program_store::read_id(id,recovered,sizeof(recovered),&got));
    assert(got==sizeof(source) && memcmp(source,recovered,got)==0);
    assert(!program_store::write_file(dir,id,type,"renamed",source,sizeof(source)+1,nullptr));
    assert(program_store::read_id(id,recovered,sizeof(recovered),&got));
    assert(memcmp(source,recovered,got)==0);
    assert(program_store::remove_id(id) && program_store::count(type)==0);
  }
}

struct StreamCapture {
  std::vector<u8> data;
  usize limit;
};

static bool capture_stream(void* context, u8 value) {
  auto& capture = *(StreamCapture*) context;
  if(capture.data.size() == capture.limit) return false;
  capture.data.push_back(value);
  return true;
}

static void test_file_stream(void) {
  for(auto type : {ProgramType::TEXT, ProgramType::TINYBASIC,
                    ProgramType::MK61, ProgramType::CHIP8, ProgramType::APP}) {
    fresh();
    const u16 size = type == ProgramType::APP ? 12000
        : type == ProgramType::TINYBASIC || type == ProgramType::CHIP8 ? 3584
        : 1500;
    std::vector<u8> text(size);
    for(u16 i = 0; i < size; ++i) text[i] = (u8) ('A' + i % 7);
    u16 id;
    assert(program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, type, "STREAM", text.data(), size, &id));
    u32 visible_size;
    assert(program_store::exported_size_id(id, visible_size) && visible_size == size);
    StreamCapture capture = {{}, size};
    const program_store::FileSink sink = {&capture, capture_stream};
    SPIFlash::resetOperationCounts();
    assert(program_store::stream_file_id(id, sink));
    const u32 read_count = SPIFlash::readOperations();
    assert(capture.data == text);
    for(usize limit : {0U, 255U, 1024U}) {
      capture = {{}, limit};
      assert(!program_store::stream_file_id(id, sink));
      assert(capture.data.size() == limit);
    }
    // Every failure of a physical read must propagate, including late CRC
    // validation after the consumer has received useful bytes.
    for(u32 fail = 0; fail < read_count; ++fail) {
      capture = {{}, size};
      SPIFlash::failReadsAfterOperations(fail);
      assert(!program_store::stream_file_id(id, sink));
      SPIFlash::clearFailure();
    }
    assert(!program_store::stream_file_id(id, {nullptr, nullptr}));
    assert(!program_store::stream_file_id(program_store::INVALID_ID, sink));
  }
  fresh();
  u16 empty;
  assert(program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::TEXT, "EMPTY", nullptr, 0, &empty));
  StreamCapture capture = {{}, 0};
  const program_store::FileSink sink = {&capture, capture_stream};
  assert(program_store::stream_file_id(empty, sink));
  assert(capture.data.empty());
  u32 visible_size = 1;
  assert(program_store::exported_size_id(empty, visible_size) && visible_size == 0);
}

static void test_font_compiler_uses_one_zx0_stream(void) {
  for(auto type : {ProgramType::FONT, ProgramType::CHIP8}) {
  fresh();
  // Valid FMK2: 64 blank 8x8 glyphs in raw bitmap mode. C9 transparently
  // compresses the binary CHIP8 fixture, while real FONT files remain raw.
  std::vector<u8> font(538, 0);
  memcpy(font.data(), "FMK2", 4);
  font[4] = 1; font[5] = 8; font[6] = 8; font[7] = 0x70;
  font[8] = 64; font[10] = 1; font[12] = 538U & 255U; font[13] = 538U >> 8U;
  font[16] = ' '; font[17] = 63;
  const u16 crc = fmk::checksum(font.data(), (usize) font.size());
  font[14] = (u8) crc; font[15] = (u8) (crc >> 8U);
  fmk::Face face;
  assert(face.open(font.data(), (usize) font.size()));
  u16 id = program_store::INVALID_ID, stored = 0;
  bool large = false, packed = false;
  assert(program_store::write_file(program_store::ROOT_ID, id, type,
                                    "STREAMFONT", font.data(), (u16) font.size(), &id));
  assert(program_store::test_file_storage_info(id, stored, large, packed));
  assert(packed == (type == ProgramType::CHIP8));
  // Prevent the opportunistic read cache from concealing repeated decodes.
  (void) program_store::read_cache_release();
  (void) program_store::vfat_stage_release_cache();
  shared_memory::Lease usb(shared_memory::Arena::OVERLAY,
                            shared_memory::Owner::USB_SCREEN, 512);
  assert(usb.ok());
  const fmk::ReadSource pull = {&id, (usize) font.size(),
      [](void* raw, usize offset, u8* output, usize length) {
        u16 received = 0;
        return program_store::read_range_id(*(u16*) raw, (u16) offset, output,
                                            (u16) length, &received) && received == length;
      }};
  const fmk::StreamSource stream = {&id, (usize) font.size(),
      [](void* raw, bool (*next)(void*, u8), void* consumer) {
        return program_store::stream_file_id(*(u16*) raw, {consumer, next});
      }};
  u8 pulled[1536], streamed[1536]; usize pull_size = 0, stream_size = 0;
  const u32 before_pull = zx0::test_decode_calls();
  SPIFlash::resetOperationCounts();
  assert(fmk::prepare(pull, pulled, sizeof(pulled), pull_size));
  const u32 pull_decodes = zx0::test_decode_calls() - before_pull;
  const u64 pull_reads = SPIFlash::readBytes();
  const u32 before_stream = zx0::test_decode_calls();
  SPIFlash::resetOperationCounts();
  assert(fmk::prepare(stream, streamed, sizeof(streamed), stream_size));
  const u32 stream_decodes = zx0::test_decode_calls() - before_stream;
  assert(pull_decodes == (packed ? 5U : 0U) && stream_decodes == (packed ? 1U : 0U));
  assert(pull_reads > SPIFlash::readBytes());
  assert(pull_size == stream_size && memcmp(pulled, streamed, pull_size) == 0);
  printf("FMK C9 %s: uncached pull=%u decodes/%llu NOR bytes; production stream=%u decodes/%llu NOR bytes\n",
         packed ? "ZX0 binary fixture" : "raw FONT", pull_decodes,
         (unsigned long long) pull_reads, stream_decodes,
         (unsigned long long) SPIFlash::readBytes());
  }
}

static void prepare_exported_size_replacement(void) {
  fresh(512U * 1024U);
  const std::vector<u8> text(300, 'A');
  assert(program_store::write_file(program_store::ROOT_ID, 42,
      ProgramType::TEXT, "SIZE", text.data(), text.size()));
}

static void test_exported_size_is_atomic_and_crc_protected(void) {
  const std::vector<u8> replacement(300, mk8::BYTE_RIGHT_ARROW);
  prepare_exported_size_replacement();
  SPIFlash::resetOperationCounts();
  assert(program_store::write_file(program_store::ROOT_ID, 42,
      ProgramType::TEXT, "SIZE", replacement.data(), replacement.size()));
  const u32 operations = SPIFlash::mutationOperations();
  assert(operations != 0);
  for(auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                    SPIFlash::Tear::Bits, SPIFlash::Tear::Complete}) {
    for(u32 cut = 0; cut <= operations; ++cut) {
      prepare_exported_size_replacement();
      SPIFlash::tearAfterOperations(cut, mode);
      (void) program_store::write_file(program_store::ROOT_ID, 42,
          ProgramType::TEXT, "SIZE", replacement.data(), replacement.size());
      SPIFlash::clearFailure();
      program_store::init();
      assert(program_store::ready());
      u8 bytes[300];
      u16 length;
      u32 size;
      assert(program_store::read_id(42, bytes, sizeof(bytes), &length));
      assert(length == sizeof(bytes));
      assert(bytes[0] == 'A' || bytes[0] == mk8::BYTE_RIGHT_ARROW);
      for(u8 byte : bytes) assert(byte == bytes[0]);
      assert(program_store::exported_size_id(42, size));
      assert(size == sizeof(bytes) * (bytes[0] == 'A' ? 1U : 3U));
      assert(program_store::move_rename(42, program_store::ROOT_ID, "RENAMED"));
      assert(program_store::test_catalog_checkpoint());
      program_store::init();
      u32 renamed_size;
      assert(program_store::exported_size_id(42, renamed_size) && renamed_size == size);
    }
  }
  prepare_exported_size_replacement();
  assert(program_store::test_catalog_checkpoint());
  const u32 address = program_store::test_catalog_page(0) * 4096 +
      42 * storage_geometry::INODE_BYTES + 20;
  SPIFlash::corrupt(address, flash.readByte(address) ^ 1U);
  SPIFlash::resetOperationCounts();
  program_store::init();
  assert(!program_store::ready());
  assert(program_store::mount_status() == program_store::MountStatus::REPAIR_REQUIRED);
  assert(SPIFlash::mutationOperations() == 0);
  u32 size;
  assert(!program_store::exported_size_id(42, size));
}

static void test_max_app_replacement_uses_full_wal_capacity(void) {
  static u8 original[program_store::MAX_APP_FILE_SIZE];
  static u8 replacement[program_store::MAX_APP_FILE_SIZE];
  static u8 recovered[program_store::MAX_APP_FILE_SIZE];
  fill_app(original, sizeof(original), 0x19);
  fill_app(replacement, sizeof(replacement), 0xB7);

  // Минимальная поддерживаемая flash даёт кластер 2 КиБ: максимальному APP
  // нужны основной inode и все десять inode-продолжений. Перенос между двумя
  // непустыми каталогами добавляет изменения обоих списков детей и проверяет
  // почти предельную v6 WAL-транзакцию, а не только простой случай в корне.
  fresh(512U * 1024U);
  u16 source_dir = program_store::INVALID_ID;
  u16 target_dir = program_store::INVALID_ID;
  assert(program_store::create_directory(
      program_store::ROOT_ID, "Source", 10, &source_dir));
  assert(program_store::create_directory(
      program_store::ROOT_ID, "Target", 11, &target_dir));
  assert(program_store::write_file(
      source_dir, 20, ProgramType::TEXT, "source sibling",
      (const u8*) "s", 1));
  assert(program_store::write_file(
      target_dir, 21, ProgramType::TEXT, "target sibling",
      (const u8*) "t", 1));

  u16 app_id = program_store::INVALID_ID;
  assert(program_store::write_file(
      source_dir, 42, ProgramType::APP, "MAXIMUM",
      original, sizeof(original), &app_id));
  assert(app_id == 42);
  assert(program_store::write_file(
      target_dir, app_id, ProgramType::APP, "MOVED MAX",
      replacement, sizeof(replacement)));

  program_store::init();
  assert(program_store::ready());
  const Entry app = by_id(app_id);
  assert(app.parent_id == target_dir);
  assert(strcmp(app.name, "MOVED MAX") == 0);
  u16 length = 0;
  assert(program_store::read_id(
      app_id, recovered, sizeof(recovered), &length));
  assert(length == sizeof(replacement));
  assert(memcmp(recovered, replacement, sizeof(replacement)) == 0);

  u16 clusters = 0;
  assert(program_store::fat_chain_count(app_id, clusters) && clusters == 41);
  assert(program_store::total_count() == 5 && program_store::used_nodes() == 5);
}

static void test_middle_file_extent_can_be_repurposed(void) {
  static u8 maximum[program_store::MAX_APP_FILE_SIZE];
  fill_app(maximum, sizeof(maximum), 0x63);
  fresh(512U * 1024U);
  constexpr u16 APP_ID = 700;
  assert(program_store::write_file(program_store::ROOT_ID, APP_ID,
                                    ProgramType::APP, "SHRINK", maximum, sizeof(maximum)));
  u16 reused = 0;
  assert(program_store::fat_chain_cluster(APP_ID, 20, reused));
  u8 small[loadable_module::HEADER_SIZE]; fill_app(small, sizeof(small), 0x21);
  assert(program_store::write_file(program_store::ROOT_ID, APP_ID,
                                    ProgramType::APP, "SHRINK", small, sizeof(small)));
  TestSource input = {small, sizeof(small)};
  assert(program_store::write_file_from_source(program_store::ROOT_ID, 900,
      ProgramType::APP, "REUSED", sizeof(small), {&input, read_test_source},
      &reused, 1));
  program_store::init();
  assert(program_store::ready() && program_store::used_nodes() == 2);
  u16 cluster = 0;
  assert(program_store::fat_first_cluster(900, cluster) && cluster == reused);
  expect_text(APP_ID, small, sizeof(small));
  expect_text(900, small, sizeof(small));
}

static void prepare_large_app_replacement(const u8* old_data, u16 size) {
  fresh();
  assert(program_store::write(
      ProgramType::APP, "ATOMIC", old_data, size));
  assert(program_store::count(ProgramType::APP) == 1);
}

static bool app_equals(const char* name, const u8* expected, u16 size) {
  static u8 recovered[program_store::MAX_APP_FILE_SIZE];
  u16 length = 0;
  return size <= sizeof(recovered) &&
         program_store::read(
             ProgramType::APP, name, recovered, sizeof(recovered), &length) &&
         length == size && memcmp(recovered, expected, size) == 0;
}

static void prepare_file_removal(u32 capacity, bool checkpoint_boundary,
                                  const u8* payload) {
  fresh(capacity);
  assert(program_store::create_directory(program_store::ROOT_ID,
                                          "files", 40, nullptr));
  const u8 keep[] = {'k'};
  assert(program_store::write_file(40, 1, ProgramType::TEXT,
                                   "left", keep, sizeof(keep)));
  assert(program_store::write_file(40, 50, ProgramType::APP,
      "TARGET", payload, program_store::MAX_APP_FILE_SIZE));
  assert(program_store::write_file(40, 100, ProgramType::TEXT,
                                   "right", keep, sizeof(keep)));
  if(checkpoint_boundary) {
    // Fill the actual WAL capacity. The removal
    // must survive every cut while checkpointing, not just its own record.
    for(u8 i = 0; program_store::test_catalog_wal_records() <
                      program_store::test_catalog_wal_capacity(); ++i) {
      char name[16];
      snprintf(name, sizeof(name), "left%02u", i);
      assert(program_store::move_rename(1, 40, name));
    }
  }
}

static void expect_removed_file_neighbours(void) {
  assert(program_store::total_count() == 3);
  assert(program_store::used_nodes() == 3);
  assert(program_store::child_count(40) == 2);
  Entry entry = {};
  assert(!program_store::entry_by_id(50, entry));
  assert(program_store::child(40, 0, entry) && entry.id == 100);
  assert(program_store::child(40, 1, entry) && entry.id == 1);
  const u8 keep[] = {'k'};
  expect_text(1, keep, sizeof(keep));
  expect_text(100, keep, sizeof(keep));
}

static void test_file_removal_is_local_and_atomic(void) {
  static u8 payload[program_store::MAX_APP_FILE_SIZE];
  fill_app(payload, sizeof(payload), 0x35);
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    for(bool checkpoint_boundary : {false, true}) {
      prepare_file_removal(capacity, checkpoint_boundary, payload);
      SPIFlash::resetOperationCounts();
      assert(program_store::remove_id(50));
      const u32 operations = SPIFlash::mutationOperations();
      if(!checkpoint_boundary) {
        // One WAL record unlinks the file and frees all its FAT extents.
        // No full-catalog orphan scan and no second cleanup transaction.
        assert(operations == 2);
        assert(SPIFlash::readOperations() < 64U);
      } else {
        assert(operations > 2);
      }
      expect_removed_file_neighbours();

      for(u32 cut = 0; cut <= operations; ++cut) {
        prepare_file_removal(capacity, checkpoint_boundary, payload);
        SPIFlash::resetOperationCounts();
        SPIFlash::failAfterOperations((i32) cut);
        const bool removed = program_store::remove_id(50);
        SPIFlash::clearFailure();
        program_store::init();
        assert(program_store::ready());
        Entry entry = {};
        if(program_store::entry_by_id(50, entry)) {
          assert(!removed);
          assert(app_equals("TARGET", payload, sizeof(payload)));
          assert(program_store::child_count(40) == 3);
          assert(program_store::remove_id(50));
        }
        expect_removed_file_neighbours();
        program_store::init();
        assert(program_store::ready());
        expect_removed_file_neighbours();
      }
    }
  }
}

static void test_large_app_power_cuts_keep_old_or_new_value(void) {
  static constexpr u16 SIZE = program_store::MAX_IMAGE1_SIZE + 1U;
  u8 old_data[SIZE];
  u8 new_data[SIZE];
  fill_app(old_data, sizeof(old_data), 0x21);
  fill_app(new_data, sizeof(new_data), 0xD4);

  prepare_large_app_replacement(old_data, SIZE);
  SPIFlash::resetOperationCounts();
  assert(program_store::write(
      ProgramType::APP, "ATOMIC", new_data, SIZE));
  const u32 operation_count = SPIFlash::mutationOperations();
  assert(operation_count >= 16U && operation_count <= 96U);

  for(u32 cut = 0; cut <= operation_count; cut++) {
    prepare_large_app_replacement(old_data, SIZE);
    SPIFlash::resetOperationCounts();
    SPIFlash::failAfterOperations((i32) cut);
    const bool committed = program_store::write(
        ProgramType::APP, "ATOMIC", new_data, SIZE);
    SPIFlash::clearFailure();

    program_store::init();
    assert(program_store::ready());
    assert(program_store::count(ProgramType::APP) == 1);
    const bool is_old = app_equals("ATOMIC", old_data, SIZE);
    const bool is_new = app_equals("ATOMIC", new_data, SIZE);
    assert(is_old || is_new);
    if(committed) assert(is_new);

    // Незавершённые COW-блоки не должны занимать слот APP или мешать повтору.
    assert(program_store::write(
        ProgramType::APP, "ATOMIC", new_data, SIZE));
    program_store::init();
    assert(program_store::ready());
    assert(program_store::count(ProgramType::APP) == 1);
    assert(app_equals("ATOMIC", new_data, SIZE));
  }
}

static void prepare_max_app_replacement(const u8* old_data) {
  fresh(512U * 1024U);
  assert(program_store::write(
      ProgramType::APP, "MAX ATOMIC", old_data,
      program_store::MAX_APP_FILE_SIZE));
  assert(program_store::count(ProgramType::APP) == 1);
}

static void test_max_app_power_cuts_are_atomic(void) {
  static u8 old_data[program_store::MAX_APP_FILE_SIZE];
  static u8 new_data[program_store::MAX_APP_FILE_SIZE];
  fill_app(old_data, sizeof(old_data), 0x48);
  fill_app(new_data, sizeof(new_data), 0xE2);

  prepare_max_app_replacement(old_data);
  SPIFlash::resetOperationCounts();
  assert(program_store::write(
      ProgramType::APP, "MAX ATOMIC", new_data, sizeof(new_data)));
  const u32 operation_count = SPIFlash::mutationOperations();
  assert(operation_count >= 300U && operation_count <= 512U);

  for(u32 cut = 0; cut <= operation_count; cut++) {
    // Проверяем каждую операцию внутри шести C5B0, дескриптора и WAL:
    // выборка здесь могла бы пропустить единственную опасную границу записи.
    prepare_max_app_replacement(old_data);
    SPIFlash::resetOperationCounts();
    SPIFlash::failAfterOperations((i32) cut);
    const bool committed = program_store::write(
        ProgramType::APP, "MAX ATOMIC", new_data, sizeof(new_data));
    SPIFlash::clearFailure();

    program_store::init();
    assert(program_store::ready());
    assert(program_store::count(ProgramType::APP) == 1);
    const bool is_old =
        app_equals("MAX ATOMIC", old_data, sizeof(old_data));
    const bool is_new =
        app_equals("MAX ATOMIC", new_data, sizeof(new_data));
    assert(is_old || is_new);
    if(committed) assert(is_new);

    assert(program_store::write(
        ProgramType::APP, "MAX ATOMIC", new_data, sizeof(new_data)));
    program_store::init();
    assert(program_store::ready());
    assert(app_equals("MAX ATOMIC", new_data, sizeof(new_data)));
  }
}

static void test_catalog_rotation_protects_app_and_borrowed_stage(void) {
  fresh(512U * 1024U);
  static u8 app[program_store::MAX_APP_FILE_SIZE];
  fill_app(app, sizeof(app), 0x6D);
  assert(program_store::write_file(program_store::ROOT_ID, 150,
      ProgramType::APP, "PINNED", app, sizeof(app)));
  assert(program_store::create_directory(program_store::ROOT_ID, "MOVING", 100));
  u8 block[512];
  for(u16 index = 0; index < 300; ++index) {
    memset(block, (u8) index, sizeof(block));
    block[0] = (u8) (index >> 8);
    assert(program_store::vfat_stage_write(1000U + index, block));
  }
  assert(borrowed_stage_sector_count() != 0);
  assert(program_store::vfat_stage_lock());
  bool entered_data_pool = false;
  // More than two circuits of the available pool: the moving catalog must
  // skip live APP blocks, stage loans, current data and GC/transient reserves.
  for(u16 index = 0; index < 320; ++index) {
    assert(program_store::move_rename(100, program_store::ROOT_ID,
                                      (index & 1) ? "MOVING" : "RENAMED"));
    if(index % 4 == 3) {
      assert(program_store::test_catalog_checkpoint());
      entered_data_pool |= program_store::test_catalog_root() >=
                           program_store::geometry().data_first_sector;
    }
  }
  assert(entered_data_pool);
  program_store::vfat_stage_unlock();
  program_store::init();
  assert(program_store::ready());
  assert(strcmp(by_id(100).name, "MOVING") == 0);
  assert(app_equals("PINNED", app, sizeof(app)));
  assert(program_store::vfat_stage_count() == 300);
  for(u16 index = 0; index < 300; ++index) {
    assert(program_store::vfat_stage_read(1000U + index, block));
    assert(block[0] == (u8) (index >> 8));
    for(u16 offset = 1; offset < sizeof(block); ++offset) assert(block[offset] == (u8) index);
  }
  assert(program_store::vfat_stage_discard_all());
  program_store::init();
  assert(program_store::ready());
  assert(app_equals("PINNED", app, sizeof(app)));
}

static void test_inode_cache_reuses_parent_and_child_blocks(void) {
#if !defined(ARDUINO_BLACKPILL_F401CC)
  fresh(16U * 1024U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "Parent", 700));
  for(u16 id = 0; id < 64; ++id) {
    char name[12]; snprintf(name, sizeof(name), "E%04u", (unsigned) id);
    assert(program_store::write_file(700, id, ProgramType::TEXT, name, nullptr, 0));
  }
  assert(program_store::test_catalog_checkpoint());
  SPIFlash::resetOperationCounts();
  for(u16 step = 0; step < 640; ++step) {
    assert(!program_store::node_id_available(700));
    assert(!program_store::node_id_available((u16) (step % 64U)));
  }
  printf("C9 inode cache: 1280 alternating parent/child lookups, reads=%u\n", SPIFlash::readOperations());
  assert(SPIFlash::readOperations() < 128);
#endif
}

static void test_inode_cache_yields_to_app(void) {
#if defined(ARDUINO_BLACKPILL_F401CC)
  using namespace shared_memory;
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    fresh(capacity);
    // These 26-byte inodes straddle a 512-byte cache line and a 4-KiB page.
    assert(program_store::write_file(program_store::ROOT_ID, 19,
        ProgramType::TEXT, "LINE", nullptr, 0));
    assert(program_store::write_file(program_store::ROOT_ID, 157,
        ProgramType::TEXT, "PAGE", nullptr, 0));
    assert(program_store::test_catalog_checkpoint());
    SPIFlash::resetOperationCounts();
    assert(program_store::node_id_available(2));
    assert(SPIFlash::readOperations() == 1 && SPIFlash::readBytes() == 512);
    assert(active_owner(Arena::APP) == Owner::PROGRAM_STORE_READ_CACHE);
    SPIFlash::resetOperationCounts();
    for(u8 repeat = 0; repeat < 32; ++repeat)
      assert(program_store::node_id_available(2));
    assert(SPIFlash::readOperations() == 0);

    // Use the real loader: it must reclaim the complete metadata cache.
    u8* const image = app_memory_test::acquire_app_memory({APP_MAX_SIZE});
    assert(image != nullptr);
    memset(image, 0xA7, APP_MAX_SIZE);
    Entry entry;
    assert(program_store::entry_by_id(19, entry) && !strcmp(entry.name, "LINE"));
    assert(program_store::entry_by_id(157, entry) && !strcmp(entry.name, "PAGE"));
    SPIFlash::resetOperationCounts();
    for(u8 repeat = 0; repeat < 32; ++repeat)
      assert(program_store::node_id_available(2));
    assert(SPIFlash::readOperations() == 32 && SPIFlash::readBytes() == 32U * 26U);
    printf("F401 inode reads: capacity=%u cold=1/512 warm32=0/0 liveAPP32=%u/%llu operations/bytes\n",
        (unsigned)capacity, (unsigned)SPIFlash::readOperations(),
        (unsigned long long)SPIFlash::readBytes());
    SPIFlash::resetOperationCounts();
    assert(!program_store::node_id_available(19));
    assert(!program_store::node_id_available(157));
    assert(SPIFlash::readOperations() == 4 && SPIFlash::readBytes() == 52);
    assert(active_owner(Arena::APP) == Owner::LOADABLE_MODULE);
    for(usize byte = 0; byte < APP_MAX_SIZE; ++byte) assert(image[byte] == 0xA7);
    SPIFlash::failReadsAfterOperations(0);
    assert(!program_store::node_id_available(2));
    SPIFlash::clearFailure();
    assert(program_store::node_id_available(2));
    app_memory_test::g_app_cache.reset();

    // A reclaimed cache must be refilled, and a failed fill must be retried.
    SPIFlash::failReadsAfterOperations(0);
    assert(!program_store::node_id_available(2));
    SPIFlash::clearFailure();
    assert(program_store::node_id_available(2));
    assert(program_store::entry_by_id(157, entry) && !strcmp(entry.name, "PAGE"));
    assert(validate_invariants());
  }
  puts("F401 inode cache: warm hits, real APP eviction, live APP fallback, boundaries and I/O retry PASS");
#endif
}

static void test_inode_cache_before_lifetime_buffers(void) {
#if defined(ARDUINO_BLACKPILL_F401CC) && MK61_SCOPED_RESIDENT_BUFFERS
  using namespace shared_memory;
  fresh(512U * 1024U);
  assert(program_store::write_file(program_store::ROOT_ID, 19,
      ProgramType::TEXT, "PIN", nullptr, 0));
  assert(program_store::test_catalog_checkpoint());
  assert(program_store::vfat_stage_release_cache());
  assert(program_store::node_id_available(2));
  assert(active_owner(Arena::APP) == Owner::PROGRAM_STORE_READ_CACHE);
  const usize gap = capacity(Arena::OVERLAY) + 512U - 25672U;
  assert(adjust_heap((i32)gap) != nullptr);
  {
    LifetimeBuffer script, graphics;
    assert(script.acquire(Owner::M61_RUNTIME, 1472));
    assert(program_store::node_id_available(2));
    assert(graphics.acquire(Owner::BASIC_GRAPHICS, 3412));
    assert(program_store::node_id_available(2));
    memset(script.data(), 0x53, script.size());
    memset(graphics.data(), 0x47, graphics.size());
    u8* const image = app_memory_test::acquire_app_memory({APP_MAX_SIZE});
    assert(image != nullptr);
    memset(image, 0xA7, APP_MAX_SIZE);
    assert(program_store::node_id_available(2));
    for(usize byte = 0; byte < APP_MAX_SIZE; ++byte) assert(image[byte] == 0xA7);
    for(usize byte = 0; byte < script.size(); ++byte) assert(script.data()[byte] == 0x53);
    for(usize byte = 0; byte < graphics.size(); ++byte) assert(graphics.data()[byte] == 0x47);
    app_memory_test::g_app_cache.reset();
  }
  assert(adjust_heap(-(i32)gap) != nullptr && validate_invariants());
  {
    // Exercise the allocator's KEEP protocol without a reentrant NOR callback.
    Lease busy(Arena::APP, Owner::PROGRAM_STORE_READ_CACHE, 512);
    assert(busy.ok() && busy.set_evictable(+[] { return EvictionDecision::KEEP; }));
    memset(busy.data(), 0x59, busy.size());
    LifetimeBuffer pending;
    assert(!pending.acquire(Owner::M61_RUNTIME, 1472));
    assert(busy.ok() && !pending.ok());
    for(usize byte = 0; byte < busy.size(); ++byte) assert(busy.data()[byte] == 0x59);
  }
  {
    // An idle, evictable real APP owner is not a metadata cache.
    Lease app(Arena::APP, Owner::LOADABLE_MODULE, 512);
    assert(app.ok() && app.set_evictable(+[] { return EvictionDecision::RELEASE; }));
    memset(app.data(), 0x41, app.size());
    LifetimeBuffer script;
    assert(script.acquire(Owner::M61_RUNTIME, 1472));
    assert(app.ok());
    for(usize byte = 0; byte < app.size(); ++byte) assert(app.data()[byte] == 0x41);
  }
  assert(validate_invariants());
  puts("F401 inode cache: cold script/graphics placement and full APP in native-sized pool PASS");
#endif
}

static void test_import_plan_erases_only_touched_scratch_pages(void) {
#if !defined(ARDUINO_BLACKPILL_F401CC)
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    fresh(capacity);
    assert(program_store::fat_projection_begin());
    const u32 before = SPIFlash::eraseCount();
    SPIFlash::resetOperationCounts();
    assert(program_store::import_plan_begin());
    assert(SPIFlash::eraseCount() == before);
    u16 target = 0, source = 0, hash = 0; u32 location = 0;
    assert(program_store::import_plan_get(2, 0, target, source));
    assert(target == program_store::INVALID_ID && source == program_store::INVALID_ID);
    assert(program_store::import_name_get(0, hash, location));
    assert(hash == 0xFFFF && location == 0xFFFFFFFFUL);
    assert(SPIFlash::mutationOperations() == 0 && SPIFlash::readOperations() == 0);
    assert(program_store::import_plan_put(2, 0, 40, 41));
    assert(program_store::import_plan_put(3, 0, 42, 43));
    assert(SPIFlash::eraseCount() == before + 1U);
    const u32 claim_offset = (u32) program_store::max_fat_clusters() * 4U +
                             (u32) program_store::max_nodes() * 2U;
    u16 crossing = 0;
    while((claim_offset + (u32) crossing * 6U) % 4096U <= 4090U) ++crossing;
    assert(crossing < program_store::max_nodes() * 2U);
    assert(program_store::import_name_put(crossing, 0x1234, 1337));
    assert(SPIFlash::eraseCount() == before + 3U);
    assert(program_store::import_name_get(crossing, hash, location));
    assert(hash == 0x1234 && location == 1337);
    assert(program_store::import_plan_get(2, 0, target, source));
    assert(target == 40 && source == 41);
    program_store::import_plan_end();
    assert(program_store::fat_projection_begin());
    const u32 next = SPIFlash::eraseCount();
    assert(program_store::import_plan_begin());
    assert(SPIFlash::eraseCount() == next);
    assert(program_store::import_plan_get(2, 0, target, source));
    assert(target == program_store::INVALID_ID && source == program_store::INVALID_ID);
    assert(program_store::import_name_get(crossing, hash, location));
    assert(hash == 0xFFFF && location == 0xFFFFFFFFUL);
    assert(program_store::import_name_put(crossing, 0xA55A, 17));
    assert(program_store::import_name_get(crossing, hash, location));
    assert(hash == 0xA55A && location == 17);
    program_store::import_plan_end();
  }
#else
  fresh(16U * 1024U * 1024U);
  assert(program_store::fat_projection_begin() && program_store::import_plan_begin());
  assert(program_store::import_plan_put(2, 0, 40, 41));
  assert(program_store::import_name_put(683, 0x1234, 1337));
  program_store::import_plan_end();
  assert(program_store::import_plan_begin());
  u16 target, source, hash; u32 location;
  assert(program_store::import_plan_get(2, 0, target, source));
  assert(target == program_store::INVALID_ID && source == program_store::INVALID_ID);
  assert(program_store::import_name_get(683, hash, location));
  assert(hash == 0xFFFF && location == 0xFFFFFFFFUL);
  program_store::import_plan_end();
#endif
}

static void test_catalog_cow_updates_only_dirty_pages(void) {
  fresh(16U * 1024U * 1024U);
  for(u16 id : {19, 157, 410, 2000}) {
    char name[16];
    snprintf(name, sizeof(name), "NODE%u", id);
    assert(program_store::create_directory(program_store::ROOT_ID, name, id));
  }
  assert(program_store::test_catalog_checkpoint());
  u32 pages[52];
  const u8 count = program_store::geometry().catalog_table_sectors;
  assert(count == 52);
  for(u8 page = 0; page < count; ++page) pages[page] = program_store::test_catalog_page(page);

  // Inode 157 spans bytes 4082..4107: both physical pages must be patched.
  // Inode 19 also straddles a 512-byte transfer within the first page.
  assert(program_store::move_rename(157, program_store::ROOT_ID, "BOUNDARY"));
  assert(program_store::move_rename(19, program_store::ROOT_ID, "CHUNK"));
  const u32 erases = SPIFlash::eraseCount();
  const u64 bytes = SPIFlash::programmedBytes();
  assert(program_store::test_catalog_checkpoint());
  assert(SPIFlash::eraseCount() - erases == 4); // two dirty pages + root + WAL
  assert(SPIFlash::programmedBytes() - bytes == 2 * 4096 + 512 + 1);
  for(u8 page = 0; page < count; ++page) {
    const u32 current = program_store::test_catalog_page(page);
    if(page < 2) assert(current != pages[page]);
    else assert(current == pages[page]);
    if(current != 0xFFFFFFFFUL) assert(program_store::test_catalog_protects(current));
  }
  SPIFlash::resetOperationCounts();
  program_store::init();
  assert(program_store::ready());
  assert(SPIFlash::mutationOperations() == 0);
  assert(strcmp(by_id(157).name, "BOUNDARY") == 0);
  assert(strcmp(by_id(19).name, "CHUNK") == 0);
  assert(strcmp(by_id(410).name, "NODE410") == 0);
  assert(strcmp(by_id(2000).name, "NODE2000") == 0);
}

static void prepare_split_catalog_checkpoint(void) {
  fresh(2U * 1024U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "BOUNDARY", 157));
  assert(program_store::create_directory(program_store::ROOT_ID, "UNTOUCHED", 410));
  assert(program_store::test_catalog_checkpoint());
  assert(program_store::move_rename(157, program_store::ROOT_ID, "COMMITTED"));
}

static void test_catalog_split_page_torn_checkpoint(void) {
  prepare_split_catalog_checkpoint();
  SPIFlash::resetOperationCounts();
  assert(program_store::test_catalog_checkpoint());
  const u32 operations = SPIFlash::mutationOperations();
  assert(operations > 16);
  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                        SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u32 cut = 0; cut <= operations; ++cut) {
    prepare_split_catalog_checkpoint();
    SPIFlash::tearAfterOperations((i32) cut, mode);
    (void) program_store::test_catalog_checkpoint();
    SPIFlash::clearFailure();
    program_store::init();
    assert(program_store::ready());
    // The rename was already committed in the old WAL before checkpoint.
    assert(strcmp(by_id(157).name, "COMMITTED") == 0);
    assert(strcmp(by_id(410).name, "UNTOUCHED") == 0);
    assert(program_store::test_catalog_checkpoint());
    program_store::init();
    assert(program_store::ready());
    assert(strcmp(by_id(157).name, "COMMITTED") == 0);
  }
}

static void test_catalog_bad_page_does_not_roll_back_committed_root(void) {
  fresh(512U * 1024U);
  assert(program_store::write(ProgramType::TEXT, "KEEP", (const u8*) "old", 3));
  assert(program_store::test_catalog_checkpoint());
  assert(program_store::write(ProgramType::TEXT, "KEEP", (const u8*) "new", 3));
  assert(program_store::test_catalog_checkpoint());
  const u32 address = program_store::test_catalog_page(0) * SPIFlash::SECTOR_SIZE;
  SPIFlash::corrupt(address, flash.readByte(address) ^ 0x10);
  SPIFlash::resetOperationCounts();
  program_store::init();
  assert(!program_store::ready());
  assert(program_store::mount_status() == program_store::MountStatus::REPAIR_REQUIRED);
  assert(SPIFlash::mutationOperations() == 0);
}

static void test_locator_repair_keeps_last_good_copy(void) {
  for(u8 missing : {0, 1})
  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                        SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u8 cut = 0; cut <= 3; ++cut) {
    fresh(512U * 1024U);
    assert(program_store::write(ProgramType::TEXT, "KEEP", (const u8*) "safe", 4));
    const u32 good_address = (1U - missing) * SPIFlash::SECTOR_SIZE;
    u8 before[72], after[72];
    assert(flash.readByteArray(good_address, before, sizeof(before)));
    SPIFlash::corrupt(missing * SPIFlash::SECTOR_SIZE, 0);
    SPIFlash::tearAfterOperations(cut, mode);
    program_store::init();
    SPIFlash::clearFailure();
    assert(flash.readByteArray(good_address, after, sizeof(after)));
    assert(memcmp(before, after, sizeof(before)) == 0);
    program_store::init();
    assert(program_store::ready());
    expect_text("KEEP", "safe");
    SPIFlash::resetOperationCounts();
    program_store::init();
    assert(program_store::ready());
    assert(SPIFlash::mutationOperations() == 0);
  }
}

static void test_two_hundred_apps_have_no_fixed_slot_limit(void) {
  fresh(16U * 1024U * 1024U);
  static constexpr u16 SIZE = program_store::MAX_IMAGE1_SIZE + 1U;
  u8 source[SIZE];
  for(u16 index = 0; index < 200; index++) {
    char name[16];
    snprintf(name, sizeof(name), "APP%03u", index);
    fill_app(source, sizeof(source), (u8) index);
    assert(program_store::write_file(
        program_store::ROOT_ID, program_store::INVALID_ID,
        ProgramType::APP, name, source, sizeof(source)));
  }
  assert(program_store::count(ProgramType::APP) == 200);
  assert(program_store::total_count() == 200);

  program_store::init();
  assert(program_store::ready());
  assert(program_store::count(ProgramType::APP) == 200);
  Entry last = {};
  assert(program_store::entry(ProgramType::APP, 199, last));
  assert(last.type == ProgramType::APP);
}

} // безымянное пространство имён

struct FullFile {
  u16 id;
  u8 seed;
};

static void full_file_name(unsigned index, char (&name)[16]) {
  snprintf(name, sizeof(name), "FULL%03u", index);
}

static void verify_full_files(const std::vector<FullFile>& files) {
  u8 expected[4096], actual[4096];
  for(unsigned index = 0; index < files.size(); ++index) {
    if(files[index].id == program_store::INVALID_ID) continue;
    char name[16];
    full_file_name(index, name);
    assert(strcmp(by_id(files[index].id).name, name) == 0);
    fill_app(expected, sizeof(expected), files[index].seed);
    u16 length = 0;
    assert(program_store::read_id(files[index].id, actual, sizeof(actual), &length));
    assert(length == sizeof(actual) && memcmp(actual, expected, length) == 0);
  }
}

static void test_large_full_delete_refill_and_torn_reclaim(void) {
  fresh(512U * 1024U);
  u8 payload[4096];
  std::vector<FullFile> files;
  for(unsigned index = 0; index < 200; ++index) {
    char name[16];
    full_file_name(index, name);
    fill_app(payload, sizeof(payload), (u8)index);
    u16 id;
    if(!program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::MK61_BINARY,
        name, payload, sizeof(payload), &id)) break;
    files.push_back({id, (u8)index});
  }
  // A 4096-byte uncompressed file needs two 4064-byte large blocks.
  const u32 physical = program_store::geometry().data_sector_count;
  assert(files.size() >= (physical - 8U) / 2U && files.size() <= physical / 2U);
  struct Reclaim {
    std::vector<u8> image;
    std::vector<FullFile> files;
    unsigned index = 0;
    u8 seed = 0;
    u32 operations = 0;
  } reclaim;
  for(unsigned round = 0; round < 8; ++round) {
    for(unsigned index = 0; index < files.size(); index += 2) {
      assert(program_store::remove_id(files[index].id));
      files[index].id = program_store::INVALID_ID;
    }
    program_store::init();
    assert(program_store::ready());
    for(unsigned index = 0; index < files.size(); index += 2) {
      std::vector<u8> image(512U * 1024U);
      assert(flash.readByteArray(0, image.data(), image.size()));
      std::vector<u32> sectors(files.size());
      for(unsigned other = 0; other < files.size(); ++other) {
        if(files[other].id == program_store::INVALID_ID) continue;
        u16 length;
        assert(program_store::test_file_record_location(
            files[other].id, sectors[other], length));
      }
      char name[16];
      full_file_name(index, name);
      const u8 seed = (u8)(index + (round + 1) * 13);
      fill_app(payload, sizeof(payload), seed);
      SPIFlash::resetOperationCounts();
      u16 id;
      assert(program_store::write_file(program_store::ROOT_ID,
          program_store::INVALID_ID, ProgramType::MK61_BINARY,
          name, payload, sizeof(payload), &id));
      const u32 operations = SPIFlash::mutationOperations();
      bool moved_survivor = false;
      for(unsigned other = 0; other < files.size(); ++other) {
        if(files[other].id == program_store::INVALID_ID) continue;
        u32 sector;
        u16 length;
        assert(program_store::test_file_record_location(files[other].id, sector, length));
        moved_survivor |= sector != sectors[other];
      }
      if(moved_survivor && operations > reclaim.operations) {
        reclaim = {image, files, index, seed, operations};
      }
      files[index] = {id, seed};
    }
    program_store::init();
    assert(program_store::ready());
    verify_full_files(files);
  }
  assert(reclaim.operations > 0);
  char name[16];
  full_file_name(reclaim.index, name);
  fill_app(payload, sizeof(payload), reclaim.seed);
  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                        SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u32 cut = 0; cut <= reclaim.operations; ++cut) {
    SPIFlash::reset(512U * 1024U);
    assert(flash.writeByteArray(0, reclaim.image.data(), reclaim.image.size()));
    program_store::init();
    assert(program_store::ready());
    SPIFlash::tearAfterOperations((i32)cut, mode);
    (void)program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::MK61_BINARY,
        name, payload, sizeof(payload));
    SPIFlash::clearFailure();
    program_store::init();
    assert(program_store::ready());
    verify_full_files(reclaim.files);
    u16 id;
    assert(program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::MK61_BINARY,
        name, payload, sizeof(payload), &id));
    auto expected = reclaim.files;
    expected[reclaim.index] = {id, reclaim.seed};
    program_store::init();
    assert(program_store::ready());
    verify_full_files(expected);
  }
  printf("C9 full/refill: files=%zu rounds=8 torn_reclaim_cases=%u PASS\n",
         files.size(), (reclaim.operations + 1) * 4);
}

static void report_catalog_wear(u32 capacity, bool reboot_each) {
  fresh(capacity);
  static u32 before[SPIFlash::MAX_CAPACITY / SPIFlash::SECTOR_SIZE];
  const u32 sectors = capacity / SPIFlash::SECTOR_SIZE;
  for(u32 sector = 0; sector < sectors; ++sector)
    before[sector] = SPIFlash::sectorEraseCount(sector);
  const u64 programmed = SPIFlash::programmedBytes();
  const u32 transactions = 2048;
  // Same workload as the pre-C7 measurement: names also go to the data log.
  // With movable metadata, count the WHOLE store, not the old fixed banks.
  for(u32 i = 0; i < transactions / 2; ++i) {
    u16 id = program_store::INVALID_ID;
    assert(program_store::create_directory(program_store::ROOT_ID,
        "wear", program_store::INVALID_ID, &id));
    if(reboot_each) { program_store::init(); assert(program_store::ready()); }
    assert(program_store::remove_id(id));
    if(reboot_each) { program_store::init(); assert(program_store::ready()); }
  }
  program_store::init();
  assert(program_store::ready());
  assert(program_store::total_count() == 0);
  u32 maximum = 0, touched = 0;
  u64 total = 0;
  const storage_geometry::Geometry geometry = program_store::geometry();
  for(u32 sector = 0; sector < sectors; ++sector) {
    const u32 count = SPIFlash::sectorEraseCount(sector) - before[sector];
    // Identity/settings must not turn into a new hot directory pointer.
    if(sector < storage_geometry::LOCATOR_SECTORS ||
       sector >= geometry.stage_first_sector) assert(count == 0);
    if(count != 0) ++touched;
    if(count > maximum) maximum = count;
    total += count;
  }
  assert(maximum <= 8 && touched >= 64);
  printf("C9 whole-store wear: capacity=%u KiB transactions=%u reboot_each=%d erases=%llu peak=%u touched=%u programmed=%llu\n",
      (unsigned) (capacity / 1024), (unsigned) transactions, reboot_each,
      (unsigned long long) total, (unsigned) maximum, (unsigned) touched,
      (unsigned long long) (SPIFlash::programmedBytes() - programmed));
}

static void benchmark_c9_raw_density(void) {
  printf("backend,capacity,payload,files,read_bytes,program_bytes,erases,peak_erase,working_bytes\n");
  for(u32 capacity : {512U * 1024U, 16U * 1024U * 1024U}) {
    for(u16 size : {0, 1, 100, 500, 512, 513, 1536, 4096, 20544}) {
      fresh(capacity);
      u16 directory = program_store::INVALID_ID;
      assert(program_store::create_directory(program_store::ROOT_ID, "Dense", program_store::INVALID_ID, &directory));
      std::vector<u8> payload(size != 0 ? size : 1), recovered(size != 0 ? size : 1);
      const ProgramType type = size > program_store::MAX_MK61_BINARY_SIZE ? ProgramType::APP : ProgramType::MK61_BINARY;
      const u64 before_program = SPIFlash::programmedBytes();
      const u32 before_erase = SPIFlash::eraseCount();
      SPIFlash::resetOperationCounts();
      std::vector<u16> ids;
      for(u16 index = 0; index + 1U < program_store::max_nodes(); ++index) {
        char name[16]; snprintf(name, sizeof(name), "F%04u", index);
        for(u16 i = 0; i < size; ++i) payload[i] = (u8) (index + i * 37U + (i >> 8U));
        u16 id = program_store::INVALID_ID;
        if(!program_store::write_file(directory, program_store::INVALID_ID, type, name, payload.data(), size, &id)) break;
        ids.push_back(id);
      }
      program_store::init(); assert(program_store::ready());
      for(usize index = 0; index < ids.size(); ++index) {
        u16 length = 0;
        assert(program_store::read_id(ids[index], recovered.data(), size, &length) && length == size);
        for(u16 i = 0; i < size; ++i) assert(recovered[i] == (u8) (index + i * 37U + (i >> 8U)));
      }
      u32 peak = 0;
      for(u32 sector = 0; sector < capacity / 4096U; ++sector) peak = peak > SPIFlash::sectorEraseCount(sector) ? peak : SPIFlash::sectorEraseCount(sector);
      printf("C9,%u,%u,%zu,%llu,%llu,%u,%u,0\n", capacity, size, ids.size(),
          (unsigned long long) SPIFlash::readBytes(),
          (unsigned long long) (SPIFlash::programmedBytes() - before_program),
          SPIFlash::eraseCount() - before_erase, peak);
      fflush(stdout);
    }
  }
}

static void test_fragmented_native_stage_compacts_before_borrow(void) {
  fresh(512U * 1024U);
  u16 root, empty, raw, host;
  assert(program_store::create_directory(program_store::ROOT_ID, "C9HIL", program_store::INVALID_ID, &root));
  assert(program_store::create_directory(root, "EMPTY", program_store::INVALID_ID, &empty));
  assert(program_store::create_directory(root, "RAW", program_store::INVALID_ID, &raw));
  assert(program_store::create_directory(root, "HOST", program_store::INVALID_ID, &host));
  std::vector<u16> ids;
  std::vector<std::pair<u16, std::vector<u8>>> raw_files;
  for(unsigned index = 0; index < 320; ++index) {
    char name[16];
    snprintf(name, sizeof(name), "E%04u", index);
    u16 id;
    assert(program_store::write_file(empty, program_store::INVALID_ID, ProgramType::TEXT, name, nullptr, 0, &id));
    ids.push_back(id);
  }
  u8 payload[4096];
  u32 state = 0xC9F12;
  for(unsigned size : {1U, 100U, 500U, 511U, 512U, 513U, 1536U, 1600U, 1601U, 4064U, 4065U, 4096U}) {
    for(unsigned index = 0; index < size; ++index) {
      state ^= state << 13; state ^= state >> 17; state ^= state << 5;
      payload[index] = (u8) state;
    }
    char name[16];
    snprintf(name, sizeof(name), "B%04u", size);
    u16 id;
    assert(program_store::write_file(raw, program_store::INVALID_ID, ProgramType::MK61_BINARY, name, payload, (u16) size, &id));
    raw_files.push_back({id, std::vector<u8>(payload, payload + size)});
  }
  program_store::init(); assert(program_store::ready());
  for(unsigned index = 0; index < 320; index += 3) {
    assert(program_store::remove_id(ids[index]));
    char name[16];
    snprintf(name, sizeof(name), "N%04u", index);
    assert(program_store::write_file(empty, program_store::INVALID_ID, ProgramType::TEXT, name, nullptr, 0, &ids[index]));
  }
  program_store::init(); assert(program_store::ready());
  u8 block[512] = {};
  std::vector<u8> before_gc(512U * 1024U);
  u32 gc_operations = 0;
  u16 gc_block = 0;
  for(u16 index = 0; index < 380; ++index) {
    // Journal appends cannot change the native catalog revision. Its first
    // change identifies the complete COW reclaim-and-loan operation.
    const u32 revision = program_store::catalog_revision();
    if(gc_operations == 0) {
      assert(flash.readByteArray(0, before_gc.data(), before_gc.size()));
      SPIFlash::resetOperationCounts();
    }
    block[0] = (u8) index; block[1] = (u8) (index >> 8);
    assert(program_store::vfat_stage_write(1000U + index, block));
    if(gc_operations == 0 && program_store::catalog_revision() != revision) {
      gc_block = index;
      gc_operations = SPIFlash::mutationOperations();
    }
  }
  program_store::init(); assert(program_store::ready());
  for(u16 index = 0; index < 380; ++index) {
    assert(program_store::vfat_stage_read(1000U + index, block));
    assert(block[0] == (u8) index && block[1] == (u8) (index >> 8));
  }
  auto verify_native = [&]() {
    for(unsigned index = 0; index < 320; ++index) {
      char name[16];
      snprintf(name, sizeof(name), index % 3 == 0 ? "N%04u" : "E%04u", index);
      const Entry entry = by_id(ids[index]);
      assert(entry.data_len == 0 && strcmp(entry.name, name) == 0);
    }
    for(const auto& file : raw_files) {
      u16 length = 0;
      assert(program_store::read_id(file.first, payload, sizeof(payload), &length));
      assert(length == file.second.size() && memcmp(payload, file.second.data(), length) == 0);
    }
    u16 count = 0;
    assert(program_store::fat_chain_count(empty, count) && count == 41);
  };
  verify_native();
  assert(gc_block >= 112 && gc_operations > 10 && gc_operations < 500);
  for(const auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix, SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
  for(u32 cut = 0; cut <= gc_operations; ++cut) {
    SPIFlash::reset(512U * 1024U);
    assert(flash.writeByteArray(0, before_gc.data(), before_gc.size()));
    program_store::init(); assert(program_store::ready());
    block[0] = (u8) gc_block; block[1] = (u8) (gc_block >> 8);
    SPIFlash::tearAfterOperations((i32) cut, mode);
    const bool committed = program_store::vfat_stage_write(1000U + gc_block, block);
    SPIFlash::clearFailure();
    program_store::init(); assert(program_store::ready()); verify_native();
    for(u16 index = 0; index < gc_block; ++index) {
      assert(program_store::vfat_stage_read(1000U + index, block));
      assert(block[0] == (u8) index && block[1] == (u8) (index >> 8));
    }
    if(committed) {
      assert(program_store::vfat_stage_read(1000U + gc_block, block));
      assert(block[0] == (u8) gc_block && block[1] == (u8) (gc_block >> 8));
    }
    block[0] = (u8) gc_block; block[1] = (u8) (gc_block >> 8);
    assert(program_store::vfat_stage_write(1000U + gc_block, block));
    program_store::init(); assert(program_store::ready()); verify_native();
  }
  printf("C9 fragmented stage: 380 blocks, first reclaim=%u, torn reclaim cases=%u PASS\n", gc_block, (gc_operations + 1) * 4);
}

static void test_verified_read_cache_ranges_and_mutations(void) {
  using namespace shared_memory;
  for(unsigned fixture = 0; fixture < 4; ++fixture) {
    fresh(16U * 1024U * 1024U);
    const u16 size = fixture == 0 || fixture == 1 ? 1536 : fixture == 2 ? 4096 : 3584;
    const bool packed = fixture == 1 || fixture == 3;
    std::vector<u8> bytes(size);
    u32 state = 0xB63F1234;
    for(u16 offset = 0; offset < size; ++offset) {
      state ^= state << 13; state ^= state >> 17; state ^= state << 5;
      bytes[offset] = (u8) state;
      if(packed && (fixture == 1 || offset >= 2000))
        bytes[offset] = fixture == 1 ? (u8) (offset % 127) : bytes[1900U + offset % 100U];
    }
    u16 id;
    const auto type = packed ? ProgramType::CHIP8 : ProgramType::MK61_BINARY;
    assert(program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, type, "CACHE", bytes.data(), size, &id));
    u16 stored = 0; bool large = false, zx = false;
    assert(program_store::test_file_storage_info(id, stored, large, zx));
    assert(zx == packed && large == (fixture >= 2));
    u8 range[32]; u16 copied = 0;
    SPIFlash::resetOperationCounts();
    const auto decodes_before = zx0::test_decode_calls();
    assert(program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    assert(copied == sizeof(range) && memcmp(range, bytes.data(), copied) == 0);
    const auto cold_reads = SPIFlash::readOperations();
    const auto cold_decodes = zx0::test_decode_calls() - decodes_before;
    SPIFlash::resetOperationCounts();
    const auto warm_decodes_before = zx0::test_decode_calls();
    for(unsigned index = 0; index < 128; ++index) {
      const u16 offset = (u16) ((index * 257U) % (size - sizeof(range)));
      assert(program_store::read_range_id(id, offset, range, sizeof(range), &copied));
      assert(copied == sizeof(range) && memcmp(range, bytes.data() + offset, copied) == 0);
    }
    const auto warm_reads = SPIFlash::readOperations();
    const auto warm_decodes = zx0::test_decode_calls() - warm_decodes_before;
#if MK61_PROGRAM_STORE_READ_CACHE_BYTES
    assert(warm_reads == 0 && warm_decodes == 0);
    assert(cold_decodes == (packed ? 1U : 0U));
    assert(program_store::read_cache_release());
#else
    assert(warm_reads > 128 && !program_store::read_cache_release());
#endif
    printf("C9 read cache fixture=%u size=%u packed=%u cold_reads=%u cold_decodes=%u warm_reads=%u warm_decodes=%u\n",
        fixture, size, packed, cold_reads, cold_decodes, warm_reads, warm_decodes);
    // An active unrelated lower owner must keep its bytes. Reading falls back
    // to the original validated stream instead of requiring a cache lease.
    (void) program_store::vfat_stage_release_cache();
    Lease owner(Arena::OVERLAY, Owner::USB_SCREEN, 512);
    assert(owner.ok()); memset(owner.data(), 0xA5, owner.size());
    assert(program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    assert(memcmp(range, bytes.data(), copied) == 0);
    for(usize offset = 0; offset < owner.size(); ++offset) assert(owner.data()[offset] == 0xA5);
    owner.reset();
    // The cache must not survive COW replacement, rename, unlink/ID reuse,
    // remount, or reformat at the same physical addresses.
    bytes[0] ^= 0x55;
    assert(program_store::write_file(program_store::ROOT_ID, id, type,
        "CACHE", bytes.data(), size));
    assert(program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    assert(memcmp(range, bytes.data(), copied) == 0);
    assert(program_store::move_rename(id, program_store::ROOT_ID, "RENAMED"));
    assert(program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    assert(memcmp(range, bytes.data(), copied) == 0);
    assert(program_store::remove_id(id));
    assert(!program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    bytes[0] ^= 0xAA;
    assert(program_store::write_file(program_store::ROOT_ID, id, type,
        "REUSED", bytes.data(), size));
    program_store::init(); assert(program_store::ready());
    assert(program_store::read_range_id(id, 0, range, sizeof(range), &copied));
    assert(memcmp(range, bytes.data(), copied) == 0);
    assert(program_store::format());
    assert(!program_store::read_range_id(id, 0, range, sizeof(range), &copied));
  }
}

static void test_read_cache_retries_io_and_crc_failures(void) {
  fresh(16U * 1024U * 1024U);
  u8 bytes[1536];
  for(usize offset = 0; offset < sizeof(bytes); ++offset) bytes[offset] = (u8) offset;
  u16 id;
  assert(program_store::write_file(program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::MK61_BINARY, "IO", bytes, sizeof(bytes), &id));
  (void) program_store::read_cache_release();
  SPIFlash::failReadsAfterOperations(0);
  u8 output[32]; u16 copied = 0;
  assert(!program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  SPIFlash::clearFailure();
  assert(program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  assert(memcmp(output, bytes, copied) == 0);
  (void) program_store::read_cache_release();
  const auto& geometry = program_store::geometry();
  // Locate this committed raw payload independently of the native reader.
  u32 address = 0;
  for(u32 at = geometry.data_first_sector * 4096U;
      at + sizeof(bytes) <= geometry.stage_first_sector * 4096U; ++at) {
    u8 candidate[32]; assert(flash.readByteArray(at, candidate, sizeof(candidate)));
    if(memcmp(candidate, bytes, sizeof(candidate)) == 0) { address = at; break; }
  }
  assert(address != 0);
  const u8 original = flash.readByte(address + 800U);
  SPIFlash::corrupt(address + 800U, original ^ 1U);
  assert(!program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  SPIFlash::corrupt(address + 800U, original);
  assert(program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  assert(memcmp(output, bytes, copied) == 0);
}

static void test_read_cache_yields_to_real_app_allocator(void) {
#if MK61_PROGRAM_STORE_READ_CACHE_BYTES
  using namespace shared_memory;
  fresh(16U * 1024U * 1024U);
  assert(program_store::vfat_stage_release_cache());
  const usize gap = shared_memory::capacity(Arena::OVERLAY) - 21728;
  assert(adjust_heap((i32) gap) != nullptr);
  u8 bytes[4096]; memset(bytes, 0x55, sizeof(bytes)); u16 id;
  assert(program_store::write_file(program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::MK61_BINARY, "BIG", bytes, sizeof(bytes), &id));
  u8 output[32]; u16 copied = 0;
  assert(program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  assert(snapshot(Arena::OVERLAY).active_owner == Owner::PROGRAM_STORE_READ_CACHE);
  assert(app_memory_test::acquire_app_memory({APP_MAX_SIZE}) != nullptr);
  assert(snapshot(Arena::OVERLAY).active_owner == Owner::NONE);
  app_memory_test::g_app_cache.reset();
  assert(adjust_heap(-(i32) gap) != nullptr);
  assert(program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  assert(memcmp(output, bytes, copied) == 0);
#endif
}

[[maybe_unused]] static shared_memory::EvictionDecision release_unpinned_app_for_test(void) {
  return shared_memory::EvictionDecision::RELEASE;
}
static void test_read_cache_does_not_reclaim_loading_app(void) {
#if MK61_PROGRAM_STORE_READ_CACHE_BYTES
  using namespace shared_memory;
  fresh(16U * 1024U * 1024U);
  u8 bytes[1536]; memset(bytes, 0x63, sizeof(bytes)); u16 id;
  assert(program_store::write_file(program_store::ROOT_ID, program_store::INVALID_ID,
      ProgramType::MK61_BINARY, "SOURCE", bytes, sizeof(bytes), &id));
  (void) program_store::read_cache_release();
  (void) program_store::vfat_stage_release_cache();
  const usize gap = shared_memory::capacity(Arena::OVERLAY) - 21728;
  assert(adjust_heap((i32) gap) != nullptr);
  Lease app(Arena::APP, Owner::LOADABLE_MODULE, APP_MAX_SIZE);
  assert(app.ok() && app.set_evictable(release_unpinned_app_for_test));
  u8* const image = app.data(); memset(image, 0xA7, app.size());
  assert(shared_memory::capacity(Arena::OVERLAY) < sizeof(bytes));
  u8 output[32]; u16 copied = 0;
  assert(program_store::read_range_id(id, 0, output, sizeof(output), &copied));
  assert(copied == sizeof(output) && memcmp(output, bytes, copied) == 0);
  assert(app.ok() && app.data() == image);
  for(usize offset = 0; offset < app.size(); ++offset) assert(image[offset] == 0xA7);
  app.reset(); assert(adjust_heap(-(i32) gap) != nullptr);
#endif
}

static void test_usb_text_cache_with_pinned_stage_and_app(void) {
#if MK61_PROGRAM_STORE_READ_CACHE_BYTES
  using namespace shared_memory;
  fresh(16U * 1024U * 1024U);
  std::vector<u8> text(3584), encoded;
  for(usize i=0;i<text.size();++i) {
    text[i]=i%3==0?mk8::BYTE_RIGHT_ARROW:i%3==1?(u8)0xDF:(u8)'A';
    const auto e=mk8::utf8(text[i]);encoded.insert(encoded.end(),e.data,e.data+e.size);
  }
  u16 id;assert(program_store::write_file(program_store::ROOT_ID,77,ProgramType::TINYBASIC,"USB",text.data(),text.size(),&id));
  assert(program_store::vfat_stage_lock());
  u8 output[512];u16 copied;
  const u32 before=zx0::test_decode_calls();
  for(usize at=0;at<encoded.size();at+=sizeof(output)) {
    assert(program_store::read_utf8_range_id(id,at,output,sizeof(output),copied));
    assert(copied==std::min(sizeof(output),encoded.size()-at));
    assert(memcmp(output,encoded.data()+at,copied)==0);
  }
  printf("USB text cache decodes=%u APPowner=%u overlay=%u capacity=%u\n",unsigned(zx0::test_decode_calls()-before),unsigned(snapshot(Arena::APP).active_owner),unsigned(snapshot(Arena::OVERLAY).active_owner),unsigned(capacity(Arena::OVERLAY)));fflush(stdout);
  assert(zx0::test_decode_calls()-before==1);
  assert(snapshot(Arena::APP).active_owner==Owner::PROGRAM_STORE_READ_CACHE);
  for(u32 at:{4U,511U,1023U,7U,5U}) {
    assert(program_store::read_utf8_range_id(id,at,output,1,copied)&&copied==1&&output[0]==encoded[at]);
  }
  Lease app(Arena::APP,Owner::LOADABLE_MODULE,APP_MAX_SIZE);
  assert(app.ok());memset(app.data(),0xA7,app.size());
  assert(program_store::read_utf8_range_id(id,0,output,sizeof(output),copied));
  assert(copied==sizeof(output)&&memcmp(output,encoded.data(),copied)==0);
  for(usize at=0;at<app.size();++at)assert(app.data()[at]==0xA7);
  app.reset();program_store::vfat_stage_unlock();
  text.assign(text.size(),'Z');
  assert(program_store::write_file(program_store::ROOT_ID,id,ProgramType::TINYBASIC,"USB",text.data(),text.size()));
  assert(program_store::read_utf8_range_id(id,5,output,3,copied)&&copied==3&&output[0]=='Z'&&output[2]=='Z');
#endif
}

static bool put_requested_cluster(u16 id, const char* name, u16 cluster, u8 value) {
  TestSource memory = {&value, 1};
  const program_store::FileSource source = {&memory, read_test_source};
  return program_store::write_file_from_source(700, id, ProgramType::TEXT,
      name, 1, source, &cluster, 1, nullptr);
}

static void test_cached_cluster_ownership_transitions() {
  fresh(16U * 1024U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "Owners", 700));
  assert(put_requested_cluster(10, "A", 1000, 'A'));
  assert(!put_requested_cluster(11, "B", 1000, 'B'));
  assert(put_requested_cluster(11, "B", 1001, 'B'));
  assert(!put_requested_cluster(12, "C", 1001, 'C'));
  assert(program_store::remove_id(11));
  assert(put_requested_cluster(12, "C", 1001, 'C'));
  assert(put_requested_cluster(10, "A", 1002, 'N'));
  assert(put_requested_cluster(13, "D", 1000, 'D'));
  assert(!put_requested_cluster(14, "E", 1002, 'E'));
  assert(program_store::import_plan_begin());
  assert(program_store::prepare_import_mapping(10));
  assert(put_requested_cluster(14, "E", 1002, 'E'));
  assert(put_requested_cluster(10, "A", 1003, 'N'));
  assert(!put_requested_cluster(15, "F", 1003, 'F'));
  program_store::import_plan_end();
  assert(program_store::ensure_directory_chain(700));
  program_store::init(); assert(program_store::ready());
  assert(program_store::used_nodes() == 5);
  for(const auto& item : {std::pair<u16,u8>{10,'N'}, {12,'C'}, {13,'D'}, {14,'E'}}) {
    const u8 value = item.second; expect_text(item.first, &value, 1);
  }
  puts("Allocation cache: create/collision/replace/delete/reuse/release/reboot PASS");
}

static void test_bulk_import_allocation_cost() {
  fresh(16U * 1024U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "Bulk", 700));
  for(u16 id = 0; id < 320; ++id) {
    char name[16]; snprintf(name, sizeof(name), "E%04u", unsigned(id));
    assert(program_store::write_file(700, id, ProgramType::TEXT, name, nullptr, 0));
  }
  assert(program_store::import_plan_begin());
  const u32 before_erases = SPIFlash::eraseCount();
  SPIFlash::resetOperationCounts();
  for(u16 index = 0; index < 320; ++index) {
    char name[16]; snprintf(name, sizeof(name), "F%04u", unsigned(index));
    assert(put_requested_cluster((u16) (320 + index), name,
                                 (u16) (1000 + index), 'A'));
  }
  const u32 reads = SPIFlash::readOperations();
  const u32 mutations = SPIFlash::mutationOperations();
  printf("Bulk320 allocation cache=%d: reads=%u mutations=%u erases=%u\n",
         MK61_C9_ALLOCATION_CACHE, reads, mutations, SPIFlash::eraseCount() - before_erases);
#if MK61_C9_ALLOCATION_CACHE
  assert(reads < 75000);
#endif
  program_store::import_plan_end();
  assert(program_store::ensure_directory_chain(700));
  program_store::init(); assert(program_store::ready() && program_store::used_nodes() == 641);
  for(u16 index = 0; index < 320; ++index) {
    const u8 value = 'A'; expect_text((u16) (320 + index), &value, 1);
  }
}

static void prepare_cached_cluster_replace() {
  fresh(16U * 1024U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "Owners", 700));
  assert(put_requested_cluster(10, "A", 1000, 'A'));
  assert(put_requested_cluster(11, "B", 1001, 'B'));
}
static void check_cached_replace_after_reboot() {
  program_store::init(); assert(program_store::ready());
  u8 data[1]; u16 length = 0, cluster = 0;
  assert(program_store::read_id(10, data, sizeof(data), &length) && length == 1);
  assert(program_store::fat_first_cluster(10, cluster));
  assert((data[0] == 'A' && cluster == 1000) || (data[0] == 'N' && cluster == 1002));
  const u8 keep = 'B'; expect_text(11, &keep, 1);
  const u16 free_cluster = cluster == 1000 ? 1002 : 1000;
  assert(put_requested_cluster(12, "C", free_cluster, 'C'));
  assert(!put_requested_cluster(13, "D", cluster, 'D'));
  const u8 expected = data[0]; expect_text(10, &expected, 1);
  expect_text(11, &keep, 1);
}
static void test_cached_allocation_faults() {
  prepare_cached_cluster_replace(); SPIFlash::resetOperationCounts();
  assert(put_requested_cluster(10, "A", 1002, 'N'));
  const u32 mutations = SPIFlash::mutationOperations(), reads = SPIFlash::readOperations();
  for(const auto tear : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix,
                         SPIFlash::Tear::Bits, SPIFlash::Tear::Complete}) {
    for(u32 cut = 0; cut <= mutations; ++cut) {
      prepare_cached_cluster_replace();
      SPIFlash::tearAfterOperations((i32) cut, tear);
      (void) put_requested_cluster(10, "A", 1002, 'N');
      SPIFlash::clearFailure(); check_cached_replace_after_reboot();
    }
  }
  for(u32 cut = 0; cut <= reads; ++cut) {
    prepare_cached_cluster_replace(); SPIFlash::failReadsAfterOperations((i32) cut);
    (void) put_requested_cluster(10, "A", 1002, 'N');
    SPIFlash::clearFailure(); check_cached_replace_after_reboot();
  }
  printf("Cached allocation: %u torn writes + %u read-failure points, owners/data/reuse PASS\n",
         4U * (mutations + 1U), reads + 1U);
}

static void test_cached_ownership_rechecks_corrupt_excluded_chain() {
#if MK61_C9_ALLOCATION_CACHE
  prepare_cached_cluster_replace();
  const auto& geometry = program_store::geometry();
  u32 sector = geometry.data_first_sector + geometry.data_sector_count;
  while(sector > geometry.data_first_sector &&
        !program_store::test_relocate_fat_chain(10, --sector)) {}
  assert(sector > geometry.data_first_sector);
  assert(put_requested_cluster(12, "C", 1004, 'C'));
  u16 cluster = 0;
  assert(program_store::fat_chain_cluster(10, 0, cluster) && cluster == 1000);
  u32 address = 0;
  for(u16 offset = 0; offset < 128; ++offset) {
    u8 marker[4]; assert(flash.readByteArray(sector * 4096U + offset, marker, 4));
    if(memcmp(marker, "F9CH", 4) == 0) { address = sector * 4096U + offset; break; }
  }
  assert(address != 0);
  const u8 original = flash.readByte(address + 16);
  // The cached Plan is warm. A flipped cluster byte now falsely points at B.
  SPIFlash::corrupt(address + 16, original ^ 1U);
  SPIFlash::resetOperationCounts();
  assert(!put_requested_cluster(10, "A", 1002, 'N'));
  assert(SPIFlash::mutationOperations() == 0);
  assert(!put_requested_cluster(13, "D", 1001, 'D'));
  const u8 keep = 'B'; expect_text(11, &keep, 1);
  SPIFlash::corrupt(address + 16, original);
  program_store::init(); assert(program_store::ready());
  assert(put_requested_cluster(10, "A", 1002, 'N'));
  puts("Cached ownership: corrupt excluded map cannot clear another owner's claim PASS");
#endif
}

static void test_stage_at_maximum_flash_capacity() {
  fresh(SPIFlash::MAX_CAPACITY);
  const auto& geometry = program_store::geometry();
  assert(geometry.physical_sectors == SPIFlash::MAX_CAPACITY / 4096U);
  assert(geometry.stage_first_sector > geometry.physical_sectors - 128U);
  u8 data[program_store::VFAT_STAGE_BLOCK_SIZE];
  u8 recovered[sizeof(data)];
  for(usize i = 0; i < sizeof(data); ++i) data[i] = (u8) (i ^ 0xA5U);
  assert(program_store::vfat_stage_write(17, data));
  program_store::init(); assert(program_store::ready());
  assert(program_store::vfat_stage_read(17, recovered));
  assert(memcmp(data, recovered, sizeof(data)) == 0);
  assert(program_store::vfat_stage_discard_all());
  assert(program_store::vfat_stage_count() == 0);
  program_store::init(); assert(!program_store::vfat_stage_exists(17));
  printf("C9 stage: maximum mock %u-MiB physical sector index/write/remount/clear PASS\n",
         unsigned(SPIFlash::MAX_CAPACITY / (1024U * 1024U)));
}

#if MK61_C9_BULK_IMPORT
static void prepare_small_import_batch(program_store::ImportFile (&files)[4], bool checkpoint, bool mixed = false) {
  fresh(512U * 1024U);
  assert(program_store::create_directory(program_store::ROOT_ID, "Host", 900));
  u8 value = 'G';
  assert(program_store::write_file(900, 50, ProgramType::MK61_BINARY, "GUARD", &value, 1));
  if(checkpoint) {
    for(u8 pad = 0; program_store::test_catalog_wal_records() < program_store::test_catalog_wal_capacity(); ++pad) {
      assert(pad < 16); value = (u8) ('H' + pad);
      assert(program_store::write_file(900, 50, ProgramType::MK61_BINARY, "GUARD", &value, 1));
    }
  }
  memset(files, 0, sizeof(files));
  for(u8 i = 0; i < 4; ++i) {
    files[i].id = i; files[i].cluster = (u16) (100U + i);
    files[i].size = i == 0 ? 0 : i == 1 ? 1 : i == 2 ? 64 : 3;
    if(!files[i].size) files[i].cluster = 0;
    snprintf(files[i].name, sizeof(files[i].name), "B%u", unsigned(i));
    memset(files[i].data, 'A' + i, sizeof(files[i].data));
  }
  if(mixed) {
    u8 old_data[64]; memset(old_data, 'O', sizeof(old_data));
    for(u8 i : {1U, 3U}) assert(program_store::write_file(900, files[i].id,
        ProgramType::TEXT, files[i].name, old_data, files[i].size));
    if(checkpoint) {
      while(program_store::test_catalog_wal_records() < program_store::test_catalog_wal_capacity()) {
        ++value;
        assert(program_store::write_file(900, 50, ProgramType::MK61_BINARY, "GUARD", &value, 1));
      }
    }
  }
  assert(program_store::vfat_stage_lock() && program_store::import_plan_begin());
}
#endif

static void test_small_import_batch_preflight_and_power_cuts(void) {
#if MK61_C9_BULK_IMPORT
  program_store::ImportFile files[4];
  prepare_small_import_batch(files, false);
  const u32 before = SPIFlash::mutationOperations();
  const auto original = files[1];
  files[1].id = files[0].id;
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original; files[1].cluster = files[2].cluster;
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original; strcpy(files[1].name, "b0");
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original; files[1].data[0] = 0;
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original; files[1].size = 65;
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original; files[1].id = 900;
  assert(!program_store::write_import_batch(900, files, 4));
  files[1] = original;
  assert(SPIFlash::mutationOperations() == before);
  program_store::import_plan_end(); program_store::vfat_stage_unlock();
  u32 cases = 0;
  for(bool mixed : {false, true}) for(bool checkpoint : {false, true}) {
    prepare_small_import_batch(files, checkpoint, mixed);
    SPIFlash::resetOperationCounts();
    assert(program_store::write_import_batch(900, files, 4));
    const u32 operations = SPIFlash::mutationOperations();
    assert(operations >= 16 && operations <= 96);
    for(auto mode : {SPIFlash::Tear::Before, SPIFlash::Tear::Prefix, SPIFlash::Tear::Bits, SPIFlash::Tear::Complete})
    for(u32 cut = 0; cut <= operations; ++cut) {
      prepare_small_import_batch(files, checkpoint, mixed);
      u8 expected_guard; u16 guard_size;
      assert(program_store::read_id(50, &expected_guard, 1, &guard_size) && guard_size == 1);
      SPIFlash::resetOperationCounts(); SPIFlash::tearAfterOperations((i32) cut, mode);
      const bool committed = program_store::write_import_batch(900, files, 4);
      SPIFlash::clearFailure(); program_store::init();
      assert(program_store::ready());
      u8 found = 0;
      for(const auto& file : files) {
        Entry entry;
        const bool exists = program_store::entry_by_id(file.id, entry);
        if(exists) {
          assert(entry.parent_id == 900 && strcmp(entry.name, file.name) == 0);
          u8 bytes[64]; u16 size;
          assert(program_store::read_id(file.id, bytes, sizeof(bytes), &size) && size == file.size);
          if(memcmp(bytes, file.data, size) == 0) ++found;
          else {
            assert(mixed && (file.id == 1 || file.id == 3));
            for(u16 i = 0; i < size; ++i) assert(bytes[i] == 'O');
          }
        } else assert(!mixed || (file.id != 1 && file.id != 3));
      }
      assert(found == 0 || found == 4);
      assert(!committed || found == 4);
      Entry guard; assert(program_store::entry_by_id(50, guard) && guard.parent_id == 900);
      u8 readback; u16 size;
      assert(program_store::read_id(50, &readback, 1, &size) && size == 1 && readback == expected_guard);
      if(found == 0) {
        assert(program_store::vfat_stage_lock() && program_store::import_plan_begin());
        assert(program_store::write_import_batch(900, files, 4));
        program_store::import_plan_end(); program_store::vfat_stage_unlock();
      }
      assert(program_store::vfat_stage_lock() && program_store::import_plan_begin());
      const u32 after_plan = SPIFlash::mutationOperations();
      assert(program_store::write_import_batch(900, files, 4));
      assert(SPIFlash::mutationOperations() == after_plan);
      program_store::import_plan_end(); program_store::vfat_stage_unlock();
      for(const auto& file : files) expect_text(file.id, file.data, file.size);
      assert(program_store::child_count(900) == 5 && program_store::used_nodes() == 6);
      ++cases;
    }
  }
  printf("C9 small import batch: preflight + %u torn-command cuts, checkpoint and retry PASS\n", cases);
#endif
}

static void test_shared_storage_excludes_writes_before_mutation() {
#if MK61_STORAGE_SHARED_TEMP
  using namespace storage_workspace;
  fresh();
  const u8 bytes[] = {1, 2, 3, 4};
  u16 directory = program_store::INVALID_ID;
  assert(program_store::create_directory(program_store::ROOT_ID, "BUSYDIR",
      program_store::INVALID_ID, &directory));
  u16 first_cluster = 0;
  assert(program_store::fat_first_cluster(directory, first_cluster));
  const program_store::FileSource chain_source = {&first_cluster,
      [](void* context, u32 offset, u8* output, usize size) -> bool {
        if(offset > 2 || size > 2 - offset) return false;
        const u16 cluster = *(u16*) context;
        const u8 data[] = {(u8) cluster, (u8) (cluster >> 8)};
        memcpy(output, data + offset, size); return true;
      }};
  u8 sector[512] = {};
  assert(program_store::vfat_stage_write(7, sector));
  const u32 before = SPIFlash::mutationOperations();
  {
    Lease scan(Owner::SIDECAR_SCAN, SIZE);
    assert(scan.ok());
    memset(scan.data(), 0xA7, SIZE);
    assert(!program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::MK61_BINARY, "BUSY", bytes, sizeof(bytes)));
    assert(!program_store::set_directory_chain(directory, 1, chain_source));
    assert(!program_store::ensure_directory_chain(directory));
    assert(!program_store::create_directory(program_store::ROOT_ID, "BLOCKED",
        program_store::INVALID_ID, nullptr));
    assert(SPIFlash::mutationOperations() == before);
    assert(program_store::vfat_stage_exists(7));
    for(usize i = 0; i < SIZE; ++i) assert(scan.data()[i] == 0xA7);
  }
  assert(program_store::write_file(program_store::ROOT_ID,
      program_store::INVALID_ID, ProgramType::MK61_BINARY, "READY", bytes, sizeof(bytes)));
  assert(!program_store::vfat_stage_exists(7));
  assert(program_store::set_directory_chain(directory, 1, chain_source));
  assert(program_store::ensure_directory_chain(directory));
  printf("Shared storage scratch: busy writer leaves stage, Flash and owner bytes unchanged; release/retry PASS\n");
#endif
}

static void test_shared_storage_batch_survives_file_writes() {
#if MK61_STORAGE_SHARED_TEMP
  using namespace storage_workspace;
  fresh();
  const u8 payload[] = {8, 9, 10, 11};
  {
    Lease batch(Owner::IMPORT_BATCH, BATCH_BYTES);
    assert(batch.ok());
    memset(batch.data(), 0xB7, BATCH_BYTES);
    Lease duplicate(Owner::IMPORT_BATCH, 1);
    Lease scan(Owner::SIDECAR_SCAN, SIZE);
    Lease oversize(Owner::FILE_WRITE, WRITE_BYTES + 1);
    assert(!duplicate.ok() && !scan.ok() && !oversize.ok());
    assert(program_store::write_file(program_store::ROOT_ID,
        program_store::INVALID_ID, ProgramType::MK61_BINARY, "WITH_BATCH",
        payload, sizeof(payload)));
    {
      Lease writer(Owner::FILE_WRITE, WRITE_BYTES);
      assert(writer.ok() && batch.data() == writer.data() + WRITE_BYTES);
      memset(writer.data(), 0xA3, WRITE_BYTES);
      Lease overlapping_scan(Owner::SIDECAR_SCAN, SIZE);
      assert(!overlapping_scan.ok());
    }
    for(usize i = 0; i < BATCH_BYTES; ++i) assert(batch.data()[i] == 0xB7);
  }
  Lease scan(Owner::SIDECAR_SCAN, SIZE);
  assert(scan.ok());
  printf("Shared storage scratch: real file write preserves live USB batch; partitions, exclusion and release PASS\n");
#endif
}

static void test_catalog_sector_reference_checks_full_width(void) {
  for(u32 high : {0x00010000UL, 0x80000000UL, 0xFFFF0000UL}) {
    fresh(512U * 1024U);
    assert(program_store::write(ProgramType::TEXT, "KEEP", (const u8*)"value", 5));
    assert(program_store::test_catalog_checkpoint());
    const u32 root = program_store::test_catalog_root() * 4096U;
    const u32 page = program_store::test_catalog_page(0);
    u8 header[512];assert(flash.readByteArray(root, header, sizeof(header)));
    put_le32(header, 80, page | high); // A valid low half must not hide bad high bits.
    const u8 state = header[5];header[5] = 0xFF;
    put_le32(header, 508, 0);const u32 crc = ~crc32_bytes(header, sizeof(header));
    header[5] = state;put_le32(header, 508, crc);
    for(usize i=0;i<sizeof(header);++i) SPIFlash::corrupt(root+i,header[i]);
    SPIFlash::resetOperationCounts();program_store::init();
    assert(!program_store::ready());
    assert(program_store::mount_status()==program_store::MountStatus::REPAIR_REQUIRED);
    assert(SPIFlash::mutationOperations()==0);
  }
  puts("Compact catalog: full-width corrupt sector references cannot alias valid pages PASS");
}
static void test_fs_temporaries_with_pinned_usb_app_and_stage(void) {
#if MK61_STORAGE_SHARED_TEMP
  using namespace shared_memory;
  fresh(512U * 1024U);assert(program_store::vfat_stage_release_cache());
  {
    // Start from an empty APP arena, including any opportunistic inode cache.
    Lease clear_cache(Arena::APP, Owner::LOADABLE_MODULE, APP_MAX_SIZE);
    assert(clear_cache.ok());
  }
  const usize original = capacity(Arena::OVERLAY);
  auto* heap = adjust_heap(0);
  {
    Lease stage(Arena::OVERLAY,Owner::VFAT_STAGE,STAGE_INDEX_SIZE);
    Lease app(Arena::APP,Owner::LOADABLE_MODULE,APP_MAX_SIZE);
    OverlayBuffer usb;assert(stage.ok() && app.ok() && usb.acquire(Owner::USB_TRANSPORT,8264));
    memset(stage.data(),0x51,stage.size());memset(app.data(),0x83,app.size());memset(usb.data(),0xD7,usb.size());
    for(unsigned cycle=0;cycle<20;cycle++) {
      u8 payload[64];memset(payload,(u8)('A'+cycle%26),sizeof(payload));u16 id=program_store::INVALID_ID;
      const bool written = program_store::write_file(program_store::ROOT_ID,id,ProgramType::TEXT,"TEMP",payload,sizeof(payload),&id);
      if(!written) fprintf(stderr,"pinned C9 cycle=%u write failure=%u detail=%u\n",cycle,(unsigned)program_store::last_write_failure(),(unsigned)program_store::last_write_failure_detail());
      assert(written);
      assert(program_store::test_catalog_checkpoint());
      u8 result[64];u16 size=0;assert(program_store::read_id(id,result,sizeof(result),&size));
      assert(size==sizeof(payload) && memcmp(result,payload,size)==0);
      assert(program_store::remove_id(id));
      assert(capacity(Arena::OVERLAY)==STAGE_INDEX_SIZE && validate_invariants());
      for(usize i=0;i<stage.size();i++)assert(stage.data()[i]==0x51);
      for(usize i=0;i<app.size();i++)assert(app.data()[i]==0x83);
      for(usize i=0;i<usb.size();i++)assert(usb.data()[i]==0xD7);
      assert(adjust_heap(0)==heap);
    }
  }
  assert(capacity(Arena::OVERLAY)==original && validate_invariants());
  puts("C9 temporary buffers: 20 real writes/checkpoints/reads/removes with pinned APP+full stage+MSC PASS");
#endif
}

static void test_streamed_language_sources() {
  struct Generated {
    u32 salt=17;
    static bool read(void* raw,u32 offset,u8* out,usize size) {
      const auto& source=*(Generated*)raw;
      for(usize i=0;i<size;++i) {
        u32 n=(offset+(u32)i+source.salt)*2654435761U;
        n^=n>>13;n*=2246822519U;n^=n>>16;
        out[i]=(u8)(' '+n%95);
      }
      return true;
    }
  } generated;
  const program_store::FileSource source={&generated,Generated::read};
  for(auto type:{ProgramType::TINYBASIC,ProgramType::FOCAL}) {
    fresh(512U*1024U);
    u16 id=program_store::INVALID_ID;
    for(u16 size:{(u16)16384,program_store::MAX_LANGUAGE_SOURCE_SIZE}) {
      assert(program_store::write_file_from_source(program_store::ROOT_ID,id,type,"STREAM",size,source,nullptr,0,&id));
      program_store::init();
      Entry entry={};assert(program_store::entry_by_id(id,entry) && entry.data_len==size);
      u8 actual[511],expected[511];
      for(u32 at=0;at<size;at+=sizeof(actual)) {
        const u16 n=(u16)std::min((u32)sizeof(actual),(u32)size-at);u16 copied=0;
        assert(program_store::read_range_id(id,(u16)at,actual,n,&copied) && copied==n);
        assert(Generated::read(&generated,at,expected,n) && !memcmp(actual,expected,n));
      }
      assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"STREAM",65535,source));
    }
    // A 64-KiB M8 source may project to 192 KiB UTF-8 on a 512-byte
    // FAT volume: cluster indexes/counts must not wrap at 255.
    const program_store::FileSource unicode={nullptr,[](void*,u32,u8* out,usize n){memset(out,0x0E,n);return true;}};
    u16 unicode_id=program_store::INVALID_ID;
    assert(program_store::write_file_from_source(program_store::ROOT_ID,unicode_id,type,"UNICODE",65534,unicode,nullptr,0,&unicode_id));
    u16 clusters=0;assert(program_store::fat_chain_count(unicode_id,clusters));
    const u32 cluster_size=(u32)program_store::geometry().sectors_per_cluster*512U;
    assert(clusters==(65534U*3U+cluster_size-1)/cluster_size);
    u32 visible=0;assert(program_store::exported_size_id(unicode_id,visible) && visible==65534U*3U);
    assert(program_store::remove_id(unicode_id));
    // A partial replacement must retain the old inode and complete source.
    generated.salt=23;SPIFlash::tearAfterOperations(4,SPIFlash::Tear::Prefix);
    assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"STREAM",65534,source));
    SPIFlash::clearFailure();program_store::init();generated.salt=17;
    u8 actual[128],expected[128];u16 copied=0;
    assert(program_store::read_range_id(id,65000,actual,sizeof(actual),&copied) && copied==sizeof(actual));
    assert(Generated::read(&generated,65000,expected,sizeof(expected)) && !memcmp(actual,expected,sizeof(actual)));
  }
  puts("Streamed source storage: BASIC/FOCAL 16/64 KiB, ranges, remount, limit and torn replacement PASS");
}

static void test_external_media_not_persisted() {
  fresh(512U*1024U);
  const auto external=ProgramType::EXTERNAL_BINARY;
  assert(!program_store::text_content(external));
  assert(!program_store::transparent_compression_enabled(external));
  assert(program_store::type_magic(external)==program_store::TYPE_MAGIC_NONE);
  ProgramType type=ProgramType::TEXT;
  assert(!program_store::type_from_magic(program_store::TYPE_MAGIC_NONE,type));
  const u8 source[]={0,255,128,13,10};u16 id=program_store::INVALID_ID;
  assert(!program_store::write_file(program_store::ROOT_ID,id,external,"RAW",source,sizeof(source),&id));
  assert(id==program_store::INVALID_ID);
  const u8 keep[]={'o','k'};
  assert(program_store::write_file(program_store::ROOT_ID,id,ProgramType::TEXT,"KEEP",keep,sizeof(keep),&id));
  assert(!program_store::write_file(program_store::ROOT_ID,id,external,"KEEP",source,1));
  expect_text(id,keep,sizeof(keep));
  puts("External binary marker: no C6/C9 magic, allocation or replacement; existing stored file intact PASS");
}
static void test_urq_binary_types() {
  const char* extensions[]={"urq","uqd","urs"};
  const char* magics[]={"C2","R1","S2"};
  struct Source {
    bool fail=false;
    static bool read(void* raw,u32 offset,u8* out,usize n) {
      if(((Source*)raw)->fail && offset>512) return false;
      for(usize i=0;i<n;++i) out[i]=(u8)((offset+i)*73U);
      return true;
    }
  } source;
  const program_store::FileSource input{&source,Source::read};
  for(unsigned index=0;index<3;++index) {
    fresh(512U*1024U);const auto type=(ProgramType)((unsigned)ProgramType::URQ+index);
    assert(!program_store::text_content(type) && !program_store::transparent_compression_enabled(type));
    assert(strcmp(program_store::file_extension(type),extensions[index])==0);
    assert(program_store::type_magic(type)==program_store::make_type_magic(magics[index][0],magics[index][1]));
    u16 id=program_store::INVALID_ID;
    assert(program_store::write_file_from_source(program_store::ROOT_ID,id,type,"URQ",61440,input,nullptr,0,&id));
    u16 stored=0;bool large=false,compressed=true;
    assert(program_store::test_file_storage_info(id,stored,large,compressed) && stored==61440 && large && !compressed);
    // Invalid streamed mapping requests must identify the rejected argument
    // without replacing the existing game/save or consuming payload bytes.
    assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"URQ",61440,input,nullptr,1));
    assert(program_store::last_write_failure()==program_store::WriteFailure::EXTENT_SHAPE);
    assert(program_store::last_write_failure_detail()==program_store::WriteFailureDetail::FAT_EXTENT_POINTER);
    const u16 bad_extent=2;
    assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"URQ",61440,input,&bad_extent,1));
    assert(program_store::last_write_failure_detail()==program_store::WriteFailureDetail::FAT_EXTENT_COUNT);
    assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"URQ",61441,input));
    source.fail=true;assert(!program_store::write_file_from_source(program_store::ROOT_ID,id,type,"URQ",61440,input));source.fail=false;
    program_store::init();u8 bytes[128],expected[128];u16 got=0;
    assert(program_store::read_range_id(id,61312,bytes,sizeof(bytes),&got) && got==sizeof(bytes));
    assert(Source::read(&source,61312,expected,sizeof(expected)) && !memcmp(bytes,expected,sizeof(bytes)));
  }
  puts("URQ binary C2/R1/S2: 60 KiB C9 ranges/remount, no recompression, quota and atomic failed-source replacement PASS");
}

static void test_source_draft_banks_on_small_flash() {
  for(u32 capacity:{512U*1024U,1024U*1024U}) {
    fresh(capacity);u8 page[512];
    assert(program_store::vfat_stage_lock(true));
    assert(!program_store::vfat_stage_lock(true));
    for(unsigned i=0;i<256;++i) {
      memset(page,(u8)i,sizeof(page));
      assert(program_store::vfat_stage_write(0x007FF000U+i,page));
    }
    program_store::vfat_stage_unlock();
    program_store::init();assert(program_store::ready());
    assert(program_store::vfat_stage_count()==256 && borrowed_stage_sector_count());
    for(unsigned i=0;i<256;++i) {
      assert(program_store::vfat_stage_read(0x007FF000U+i,page));
      for(auto byte:page)assert(byte==(u8)i);
    }
    program_store::vfat_stage_forget(0x007FF000U,256);
    assert(program_store::vfat_stage_count()==0);
  }
  puts("Source draft banks: 256 pages on 512-KiB/1-MiB NOR, exclusive lock and reboot PASS");
}
#include "program_store_lookup_cases.inc"
#if defined(LANGUAGE_FLASH_FS_COMPILER_TEST)
#include "language_flash_store_cases.inc"
#include "language_flash_fs_cases.inc"
#endif
int main(int argc, char** argv) {
  test_bounded_le_fields();
  if(argc == 2 && !strcmp(argv[1], "--inode-cache")) {
    test_inode_cache_yields_to_app(); test_inode_cache_before_lifetime_buffers(); return 0;
  }
  if(argc==2 && !strcmp(argv[1],"--catalog-lookup")){test_catalog_only_child_lookup();return 0;}
#if defined(LANGUAGE_FLASH_FS_COMPILER_TEST)
  if(argc==2 && strcmp(argv[1],"--language-flash")==0){test_language_flash_store();test_language_flash_repeated_run_io();
    test_language_flash_store_background_boundaries();
    test_language_flash_compiler_on_c9();
    return 0;}
#endif
  test_catalog_only_child_lookup();
  test_streamed_language_sources();
  test_external_media_not_persisted();
  test_urq_binary_types();
  test_source_draft_banks_on_small_flash();
  test_catalog_sector_reference_checks_full_width();
  test_fs_temporaries_with_pinned_usb_app_and_stage();
  test_shared_storage_excludes_writes_before_mutation();
  test_shared_storage_batch_survives_file_writes();
  if(argc == 2 && strcmp(argv[1], "--stage-max-capacity") == 0) {
    test_stage_at_maximum_flash_capacity(); return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--allocation-cache") == 0) { test_cached_cluster_ownership_transitions(); test_bulk_import_allocation_cost(); test_cached_allocation_faults(); test_cached_ownership_rechecks_corrupt_excluded_chain(); return 0; }
  if(argc == 2 && strcmp(argv[1], "--read-cache") == 0) {
    test_verified_read_cache_ranges_and_mutations();
    test_read_cache_retries_io_and_crc_failures();
    test_read_cache_yields_to_real_app_allocator();
    test_read_cache_does_not_reclaim_loading_app();
    test_usb_text_cache_with_pinned_stage_and_app();
    return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--fragmented-stage") == 0) {
    test_fragmented_native_stage_compacts_before_borrow(); return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--raw-density") == 0) { benchmark_c9_raw_density(); return 0; }
  if(argc == 2 && strcmp(argv[1], "--app-stage-cache") == 0) {
    test_app_reclaims_only_an_idle_stage_cache();
    test_local_write_with_evicted_empty_stage_cache();
    return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--full-refill") == 0) {
    test_large_full_delete_refill_and_torn_reclaim();
    return 0;
  }
  if(argc == 2 && (strcmp(argv[1], "--catalog-wear") == 0 ||
                  strcmp(argv[1], "--catalog-wear-reboot") == 0)) {
    const bool reboot_each = strcmp(argv[1], "--catalog-wear-reboot") == 0;
    report_catalog_wear(512U * 1024U, reboot_each);
    report_catalog_wear(16U * 1024U * 1024U, reboot_each);
    return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--c9-density") == 0) {
    test_small_zx0_replacement_reuses_logical_fat_extents(); return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--font-stream") == 0) {
    test_font_compiler_uses_one_zx0_stream(); return 0;
  }
  if(argc == 2 && strcmp(argv[1], "--import-batch") == 0) { test_small_import_batch_preflight_and_power_cuts(); return 0; }
  assert(argc == 1);
  test_small_import_batch_preflight_and_power_cuts();
  test_stage_at_maximum_flash_capacity();
  test_cached_cluster_ownership_transitions();
  test_bulk_import_allocation_cost();
  test_cached_allocation_faults();
  test_cached_ownership_rechecks_corrupt_excluded_chain();
  test_verified_read_cache_ranges_and_mutations();
  test_read_cache_retries_io_and_crc_failures();
  test_read_cache_yields_to_real_app_allocator();
  test_read_cache_does_not_reclaim_loading_app();
  test_usb_text_cache_with_pinned_stage_and_app();
  test_file_stream();
  test_font_compiler_uses_one_zx0_stream();
  test_exported_size_is_atomic_and_crc_protected();
#if MK61_DISK_ACTIVITY_SUPPORTED
  test_disk_activity_scope();
#endif
  test_mk61_binary_roundtrip_quota_and_paths();
  test_sheet_type_roundtrip_quota_and_paths();
  test_dynamic_geometry_and_lazy_format();
  test_roundtrip_ranges_and_noop();
  test_tinybasic_expanded_source_quota();
  test_image_type_roundtrip_and_quota();
  test_chip8_type_roundtrip_and_quota();
  test_large_font_roundtrip_on_f411();
  test_markdown_type_roundtrip_without_catalog_migration();
  test_transparent_small_zx0_records();
  test_compression_policy_and_large_to_small_choice();
  test_large_app_sequential_read_cost();
  test_small_zx0_replacement_reuses_logical_fat_extents();
  test_large_zx0_chip8_roundtrip();
  test_mixed_order_compression_churn();
  test_zx0_replacement_power_cuts();
  test_arbitrary_nested_directories();
  test_cached_path_lookups_observe_mutations();
  test_paths_and_recursive_tree_operations();
  test_file_type_metadata();
  test_explorer_autoexec_is_a_direct_script_child();
  test_system_apps_are_resolved_only_from_system_directory();
  test_directory_depth_limit_includes_moved_subtrees();
  test_names_and_exact_preferred_ids();
  test_directory_extents_are_persistent();
  test_local_mutation_invalidates_only_an_unlocked_fat_stage();
  test_directory_extent_batch_trim_is_power_safe();
  test_directory_removal_batches_extents();
  test_quota_grows_beyond_legacy_128();
  test_sequential_directory_walk_is_linear();
  test_root_dirent_quota_is_exact_and_atomic();
  test_corrupt_wal_tail_rolls_back_and_recovers();
  test_corrupt_catalog_requires_explicit_format();
  test_catalog_rotation_protects_app_and_borrowed_stage();
  test_inode_cache_reuses_parent_and_child_blocks();
  test_inode_cache_yields_to_app();
  test_inode_cache_before_lifetime_buffers();
  test_import_plan_erases_only_touched_scratch_pages();
  test_catalog_cow_updates_only_dirty_pages();
  test_catalog_split_page_torn_checkpoint();
  test_catalog_bad_page_does_not_roll_back_committed_root();
  test_locator_repair_keeps_last_good_copy();
  test_checkpoint_power_cuts_are_atomic();
  test_power_cuts_are_atomic_and_retryable();
  test_gc_preserves_live_records();
  test_compressed_rename_survives_source_sector_gc();
  test_prepared_zx0_survives_gc_before_emit();
  test_gc_power_cuts_are_atomic_and_recoverable();
  test_stage_journal_survives_reboot_and_churn();
  test_stage_overlay_lock_and_terminal_narrowing();
  test_app_reclaims_only_an_idle_stage_cache();
  test_local_write_with_evicted_empty_stage_cache();
  test_stage_indexes_large_unique_write_burst();
  test_stage_borrow_preserves_mapping_only_sector();
  test_fragmented_native_stage_compacts_before_borrow();
  test_small_stage_borrows_free_data_sectors();
  test_small_stage_borrow_power_cuts();
  test_small_stage_reports_full_without_losing_data();
  test_stage_power_cut_keeps_previous_value();
  test_stage_compacts_when_every_normal_sector_is_live();
  test_stage_compaction_power_cuts_are_recoverable();
  test_reformat_invalidates_stage_and_erases_it_lazily();
  test_reformat_discards_all_catalog_nodes();
  test_settings_reservation_and_capacity_mismatch();
  test_geometry_migration_preserves_settings();
  test_counterfeit_capacity_is_measured_not_trusted();
  test_underreported_capacity_uses_the_whole_device();
  test_declared_geometry_change_forces_a_fresh_probe();
  test_c1_to_c4_layouts_format_once_with_bounded_erases();
  test_large_app_roundtrip_ranges_rename_and_reboot();
  test_file_removal_is_local_and_atomic();
  test_max_app_replacement_uses_full_wal_capacity();
  test_large_app_power_cuts_keep_old_or_new_value();
  test_max_app_power_cuts_are_atomic();
  test_large_full_delete_refill_and_torn_reclaim();
  test_middle_file_extent_can_be_repurposed();
  test_two_hundred_apps_have_no_fixed_slot_limit();
  report_catalog_wear(512U * 1024U, true);
  report_catalog_wear(16U * 1024U * 1024U, false);
  const shared_memory::Snapshot workspace =
      shared_memory::snapshot(shared_memory::Arena::WORKSPACE);
  assert(workspace.acquisitions != 0);
  assert(workspace.high_water == shared_memory::WORKSPACE_SIZE);
  assert(workspace.active_owner == shared_memory::Owner::NONE);
  printf("program_store_self_test: ok\n");
  return 0;
}
