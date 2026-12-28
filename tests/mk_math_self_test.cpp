// Хостовый самотест подсистемы CORE в mk_math.
//
// Собирает настоящее ядро МК-61 (mk61emu_core.cpp) вместе с математической
// подсистемой CORE (mk_math_core.cpp) и проверяет совпадение всех трансцендентных
// функций с libm в пределах 8-разрядной точности калькулятора, работу pow(),
// согласованность чистых вспомогательных функций без libm с <math.h> и
// неизменность рабочего пользовательского состояния при аренде ядра.

#include <cmath>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <initializer_list>
#include <vector>

#include "mk_math.hpp"       // MK61_MATH_BACKEND == CORE (задаётся через -D)
#include "mk61emu_core.h"
#include "language_workspace.hpp"
#include "shared_memory.hpp"
#include "internal_statistics.hpp"
#include "workspace_swap.hpp"

static_assert(MK61_MATH_BACKEND_BINARY64 == 0, "saved BINARY64 setting changed");
static_assert(MK61_MATH_BACKEND_CORE == 1, "saved CORE setting changed");
static_assert(MK61_MATH_BACKEND == MK61_MATH_BACKEND_CORE,
              "this suite must exercise the CORE backend");

static int g_failures = 0;

#if MK61_CORE_BODY_PROFILE
struct RankedBody {
  core_61::RomChip chip;
  u8 region;
  u8 microprogram;
  u64 calls;
};

static const char* body_chip_name(core_61::RomChip chip) {
  switch(chip) {
    case core_61::RomChip::IK1302: return "IK02";
    case core_61::RomChip::IK1303: return "IK03";
    case core_61::RomChip::IK1306: return "IK06";
  }
  return "IK??";
}

static void dump_body_profile(void) {
  static constexpr usize TOP_COUNT = 32;
  RankedBody top[TOP_COUNT] = {};
  usize distinct = 0;
  bool rom_bodies[3][core_61::BODY_PROFILE_REGION_COUNT]
                 [core_61::BODY_PROFILE_MICROPROGRAM_COUNT] = {};

  for(u8 chip = 0; chip < 3; chip++) {
    for(usize address = 0; address < 256; address++) {
      const u32 instruction = core_61::rom_command_instruction(
          (core_61::RomChip) chip, (u8) address);
      const u8 body[3] = {
        (u8) instruction,
        (u8) (instruction >> 8),
        (u8) ((u8) (instruction >> 16) > 0x1FU
            ? 0x5FU : (u8) (instruction >> 16))
      };
      for(u8 region = 0; region < 3; region++) {
        if(body[region] < core_61::BODY_PROFILE_MICROPROGRAM_COUNT)
          rom_bodies[chip][region][body[region]] = true;
      }
    }
  }

  usize rom_distinct = 0;
  for(u8 chip = 0; chip < 3; chip++) {
    for(u8 region = 0; region < 3; region++) {
      for(u8 body = 0;
          body < core_61::BODY_PROFILE_MICROPROGRAM_COUNT; body++) {
        if(rom_bodies[chip][region][body]) rom_distinct++;
      }
    }
  }

  for(u8 chip = 0; chip < 3; chip++) {
    for(u8 region = 0; region < core_61::BODY_PROFILE_REGION_COUNT;
        region++) {
      for(u8 microprogram = 0;
          microprogram < core_61::BODY_PROFILE_MICROPROGRAM_COUNT;
          microprogram++) {
        const u64 calls = core_61::body_profile_count(
            (core_61::RomChip) chip, region, microprogram);
        if(calls == 0) continue;
        distinct++;
        for(usize position = 0; position < TOP_COUNT; position++) {
          if(calls <= top[position].calls) continue;
          for(usize move = TOP_COUNT - 1; move > position; move--)
            top[move] = top[move - 1];
          top[position] = {
              (core_61::RomChip) chip, region, microprogram, calls};
          break;
        }
      }
    }
  }

  const u64 total = core_61::body_profile_total();
  std::printf(
      "core body profile: total=%llu observed=%lu rom_distinct=%lu\n",
      (unsigned long long) total, (unsigned long) distinct,
      (unsigned long) rom_distinct);
  u64 cumulative = 0;
  usize bodies_for_90_percent = 0;
  for(usize rank = 0; rank < TOP_COUNT && top[rank].calls != 0; rank++) {
    cumulative += top[rank].calls;
    const double coverage = total == 0
        ? 0.0 : 100.0 * (double) cumulative / (double) total;
    std::printf("  %2lu %-4s r%u mp=%02X calls=%llu cumulative=%6.2f%%\n",
        (unsigned long) (rank + 1), body_chip_name(top[rank].chip),
        (unsigned) (top[rank].region + 1),
        (unsigned) top[rank].microprogram,
        (unsigned long long) top[rank].calls, coverage);
    if(bodies_for_90_percent == 0 && coverage >= 90.0)
      bodies_for_90_percent = rank + 1;
  }
  std::printf("  bodies_for_90_percent=%lu\n",
      (unsigned long) bodies_for_90_percent);
}
#endif

static void check_near(const char* label, double got, double want, double tol) {
  const double diff = std::fabs(got - want);
  const double scale = std::fabs(want) > 1.0 ? std::fabs(want) : 1.0;
  if(!std::isfinite(got) || !std::isfinite(want) ||
     diff > tol * scale) {
    std::printf("  FAIL %-14s got=%.10g want=%.10g diff=%.3g\n", label, got, want, diff);
    g_failures++;
  } else {
    std::printf("  ok   %-14s got=%.10g want=%.10g\n", label, got, want);
  }
}

static void check_true(const char* label, bool cond) {
  if(!cond) {
    std::printf("  FAIL %s\n", label);
    g_failures++;
  } else {
    std::printf("  ok   %s\n", label);
  }
}

static const char SYMBOLS[16] = {
    '0','1','2','3','4','5','6','7','8','9','-',' ',' ',' ',' ',' '
};

// Читает любой рабочий регистр стека так же, как интерпретаторы читают X.
static double read_live_reg(stack reg) {
  char value[15];
  value[14] = 0;
  read_stack_register(reg, value, SYMBOLS);

  char buffer[24];
  char* out = buffer;
  if(value[0] == '-') *out++ = '-';
  for(int i = 1; i <= 9; i++) {
    if(value[i] == ' ') continue;
    *out++ = value[i];
  }
  *out++ = 'e';
  *out++ = (value[11] == '-') ? '-' : '+';
  *out++ = value[12];
  *out++ = value[13];
  *out = 0;
  return mk_math::atof(buffer);
}

static double read_live_x(void) { return read_live_reg(stack::X); }

struct MatrixKey { int x, y; };

struct RomHookProbe {
  int calls;
  u8 last_address;
  u8 last_replacement;
  u8 replacement;
  bool replace;
  bool arrays_present;
};

struct CommandHookProbe {
  int calls;
  core_61::Mk61CommandHookPhase last_phase;
  core_61::Mk61CommandSource last_source;
  u8 last_opcode;
  u8 last_replacement;
  u32 last_sequence;
  bool replace;
  u8 replacement;
  bool override_x;
  bool try_nested_registration;
  core_61::Mk61CommandHookHandle nested_registration;
  int order_tag;
  int* order_log;
  int* order_count;
};

struct ProgramBoundaryProbe {
  int calls;
  u8 target;
  u8 last_address;
  u8 last_opcode;
  bool yield;
  u8 addresses[16];
  u8 opcodes[16];
};

static bool program_boundary_probe(
    const core_61::Mk61ProgramBoundaryContext& context, void* user_data) {
  ProgramBoundaryProbe* const probe = (ProgramBoundaryProbe*) user_data;
  if(probe->calls < (int) (sizeof(probe->addresses) / sizeof(probe->addresses[0]))) {
    probe->addresses[probe->calls] = context.address;
    probe->opcodes[probe->calls] = context.opcode;
  }
  probe->calls++;
  probe->last_address = context.address;
  probe->last_opcode = context.opcode;
  return probe->yield && context.address == probe->target;
}

static void rom_hook_probe(core_61::RomCommandHookContext& context, void* user_data) {
  RomHookProbe* const probe = (RomHookProbe*) user_data;
  probe->calls++;
  probe->last_address = context.address;
  probe->last_replacement = context.replacement_address;
  probe->arrays_present = context.r != nullptr && context.st != nullptr;
  if(probe->replace) context.replacement_address = probe->replacement;
}

static void command_hook_probe(
    core_61::Mk61CommandHookContext& context, void* user_data) {
  CommandHookProbe* const probe = (CommandHookProbe*) user_data;
  probe->calls++;
  probe->last_phase = context.phase;
  probe->last_source = context.source;
  probe->last_opcode = context.opcode;
  probe->last_replacement = context.replacement_opcode;
  probe->last_sequence = context.sequence;
  if(probe->order_log != nullptr && probe->order_count != nullptr) {
    probe->order_log[(*probe->order_count)++] = probe->order_tag;
  }
  if(probe->try_nested_registration) {
    probe->nested_registration = core_61::register_mk61_command_hook(
        0x00, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
        &command_hook_probe, probe);
  }
  if(context.phase == core_61::Mk61CommandHookPhase::BEFORE_EXECUTE && probe->replace) {
    context.replacement_opcode = probe->replacement;
  }
  if(context.phase == core_61::Mk61CommandHookPhase::AFTER_EXECUTE && probe->override_x) {
    // bcd_value следует порядку цифр в последовательном кольце (сначала младшая
    // цифра дисплея), поэтому 4.2424242 кодируется как 0x24242424.
    const core_61::bcd_value replacement_x = {0x24242424U, 0};
    core_61::set_stack_register(stack::X, &replacement_x);
  }
}

static void press_matrix(MatrixKey key) {
  core_61::clear_displayed();
  for(int i = 0; i < 4; i++) {
    MK61Emu_SetKeyPress(key.x, key.y);
    core_61::step();
    if(core_61::is_RUN()) break;
  }
  MK61Emu_SetKeyPress(0, 0);
  for(int i = 0; i < 512; i++) {
    core_61::step();
    if(core_61::is_RUN() || core_61::is_displayed()) break;
  }
}

// Повторяет hidden_press_key() из calculator_control.cpp, которая рассчитывает на очистку
// эмулируемой матрицы в core_61::step(), а не на вызов SetKeyPress(0, 0).
static void press_matrix_without_explicit_release(MatrixKey key) {
  core_61::clear_displayed();
  for(int i = 0; i < 4; i++) {
    MK61Emu_SetKeyPress(key.x, key.y);
    core_61::step();
    if(core_61::is_RUN()) break;
  }
  for(int i = 0; i < 64; i++) {
    core_61::step();
    if(core_61::is_RUN() || core_61::is_displayed()) break;
  }
  core_61::clear_displayed();
}

static MatrixKey digit_key(u8 digit) {
  return {(int) digit + 2, 1};
}

static void set_x_bcd(u32 mantissa, u16 signs_and_pow = 0) {
  const core_61::bcd_value value = {mantissa, signs_and_pow};
  core_61::set_stack_register(stack::X, &value);
}

static void store_direct(u8 reg, u32 mantissa) {
  set_x_bcd(mantissa);
  press_matrix({6, 9}); // X->P
  press_matrix(digit_key(reg));
}

static void set_register_integer(u8 reg, u32 value) {
  // R_A..R_F have no single decimal key in the matrix. Seed the public ring
  // layout directly so the same indirect-opcode test covers all 16 registers.
  const usize base = (usize) reg * MK61_MEMORY_PAGE_TETRADES;
  u8 exponent = 0;
  u32 leading = value;
  while(leading >= 10U) { leading /= 10U; exponent++; }
  u8 digits[8] = {};
  for(int index = exponent; index >= 0; --index) {
    digits[index] = (u8) (value % 10U);
    value /= 10U;
  }
  for(u8 index = 0; index < 8; ++index)
    ringM[base + 21U - (usize) index * 3U] = digits[index];
  ringM[base + 24U] = 0;
  ringM[base + 27U] = exponent % 10U;
  ringM[base + 30U] = exponent / 10U;
  ringM[base + 33U] = 0;
}

static double read_register_decimal(u8 reg) {
  char value[15] = {};
  MK61Emu_ReadRegister(reg, value, SYMBOLS);
  const int exponent = (value[12] - '0') * 10 + (value[13] - '0');
  return std::strtod(value, nullptr) *
      std::pow(10.0, value[11] == '-' ? -exponent : exponent);
}

static void prepare_indirect_registers(void) {
  core_61::enable();
  store_direct(5, 0x11111111U);
  store_direct(6, 0x22222222U);
  store_direct(7, 0x00000005U);
  store_direct(8, 0x00000006U);
}

static void press_kip7(void) {
  press_matrix({10, 9}); // K
  press_matrix({8, 9});  // P->X
  press_matrix(digit_key(7));
}

static bool run_program(const u8* code, usize length, bool resume_context=false) {
  u8 page[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  for(usize i = 0; i < core_61::program_steps(); i++) page[i] = 0x50;
  for(usize i = 0; i < length && i < core_61::program_steps(); i++) page[i] = code[i];
  core_61::set_code_page(page);
  core_61::set_IP(0);
  press_matrix({2, 9}); // C/P
  bool restored=true;
  for(int i = 0; i < 256 && core_61::is_RUN(); i++) {
    if(resume_context) {
      core_61::ContextBuffer snapshot={};
      restored=core_61::save_context(snapshot) &&
          core_61::restore_context(snapshot) && restored;
    }
    core_61::step();
  }
  return restored;
}

static constexpr usize MS_PROGRAM_BYTE_HIGH_TETRADES[
    MK61_PROGRAM_STEPS_PER_PAGE] = {41, 5, 11, 17, 23, 29, 35};

static usize ring_lane_tetrade(usize page, usize lane, usize tetrade) {
  return page * MK61_MEMORY_PAGE_TETRADES + lane + tetrade * 3U;
}

static void set_ms_program_byte(usize address, u8 opcode) {
  const usize page = address / MK61_PROGRAM_STEPS_PER_PAGE;
  const usize slot = address % MK61_PROGRAM_STEPS_PER_PAGE;
  const usize high = page * MK61_MEMORY_PAGE_TETRADES +
      MS_PROGRAM_BYTE_HIGH_TETRADES[slot] - 1U;
  ringM[high] = opcode >> 4;
  ringM[high - 3U] = opcode & 0x0FU;
}

static u8 get_ms_program_byte(usize address) {
  const usize page = address / MK61_PROGRAM_STEPS_PER_PAGE;
  const usize slot = address % MK61_PROGRAM_STEPS_PER_PAGE;
  const usize high = page * MK61_MEMORY_PAGE_TETRADES +
      MS_PROGRAM_BYTE_HIGH_TETRADES[slot] - 1U;
  return (u8) ((ringM[high] << 4) | ringM[high - 3U]);
}

static void press_k_digit(u8 digit) {
  press_matrix({10, 9}); // K
  press_matrix(digit_key(digit));
}

static void test_ms_exchange_commands(void) {
  std::printf("expanded Ms exchange commands 55/56:\n");
  core_61::configure_random_seed(false, 1);
  check_true("expanded Ms has nine pages",
      MK61_EXPANDED_MS_PAGES == 9 &&
      MK61_EXPANDED_MS_PROGRAM_STEPS == 63);

  // 55 / K 1: nine complete numeric words are exchanged between M1
  // (R0..R8) and M2 (Ms).  The two non-numeric tetras in every page and the
  // remaining registers/program must not be touched.
  core_61::set_expanded_program_mode(true);
  core_61::enable();
  u8 code_before[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  for(usize address = 0; address < core_61::program_steps(); address++)
    code_before[address] = (u8) (address % 10U);
  core_61::set_code_page(code_before);

  u8 data_before[16][14] = {};
  u8 ms_before[MK61_EXPANDED_MS_PAGES][14] = {};
  for(usize page = 0; page < 16; page++) {
    for(usize tetrade = 0; tetrade < 14; tetrade++) {
      data_before[page][tetrade] =
          (u8) ((page * 3U + tetrade + 1U) % 10U);
      ringM[ring_lane_tetrade(page, 0, tetrade)] =
          data_before[page][tetrade];
      if(page < MK61_EXPANDED_MS_PAGES) {
        ms_before[page][tetrade] =
            (u8) ((page * 7U + tetrade + 4U) % 10U);
        ringM[ring_lane_tetrade(page, 1, tetrade)] =
            ms_before[page][tetrade];
      }
    }
  }

  CommandHookProbe data_after = {};
  const core_61::Mk61CommandHookHandle data_after_handle =
      core_61::register_mk61_command_hook(
          0x55, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &data_after);
  check_true("55 AFTER hook registered",
      data_after_handle != core_61::INVALID_MK61_COMMAND_HOOK);
  press_k_digit(1); // K PV / K 1

  bool numeric_words_swapped = true;
  bool service_tetrades_untouched = true;
  bool later_registers_untouched = true;
  for(usize page = 0; page < MK61_EXPANDED_MS_PAGES; page++) {
    for(usize tetrade = 0; tetrade < 12; tetrade++) {
      numeric_words_swapped &=
          ringM[ring_lane_tetrade(page, 0, tetrade)] ==
              ms_before[page][tetrade] &&
          ringM[ring_lane_tetrade(page, 1, tetrade)] ==
              data_before[page][tetrade];
    }
    for(usize tetrade = 12; tetrade < 14; tetrade++) {
      service_tetrades_untouched &=
          ringM[ring_lane_tetrade(page, 0, tetrade)] ==
              data_before[page][tetrade] &&
          ringM[ring_lane_tetrade(page, 1, tetrade)] ==
              ms_before[page][tetrade];
    }
  }
  for(usize page = MK61_EXPANDED_MS_PAGES; page < 16; page++) {
    for(usize tetrade = 0; tetrade < 14; tetrade++) {
      later_registers_untouched &=
          ringM[ring_lane_tetrade(page, 0, tetrade)] ==
              data_before[page][tetrade];
    }
  }
  u8 code_after[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  core_61::get_code_page(code_after);
  check_true("55 swaps R0..R8 with nine Ms words", numeric_words_swapped);
  check_true("55 preserves page service tetras", service_tetrades_untouched);
  check_true("55 preserves R9..RF", later_registers_untouched);
  check_true("55 preserves program",
      std::memcmp(code_before, code_after,
                  MK61_EXPANDED_PROGRAM_STEPS) == 0);
  check_true("55 hook reports keyboard command",
      data_after.calls == 1 &&
      data_after.last_source == core_61::Mk61CommandSource::KEYBOARD &&
      data_after.last_opcode == 0x55 &&
      data_after.last_replacement == 0x55);

  press_k_digit(1);
  bool data_exchange_reversed = true;
  for(usize page = 0; page < MK61_EXPANDED_MS_PAGES; page++) {
    for(usize tetrade = 0; tetrade < 14; tetrade++) {
      data_exchange_reversed &=
          ringM[ring_lane_tetrade(page, 0, tetrade)] ==
              data_before[page][tetrade] &&
          ringM[ring_lane_tetrade(page, 1, tetrade)] ==
              ms_before[page][tetrade];
    }
  }
  check_true("55 is reversible", data_exchange_reversed);
  check_true("55 AFTER fires once per exchange", data_after.calls == 2);
  check_true("remove 55 AFTER hook",
      core_61::unregister_mk61_command_hook(data_after_handle));

  // 56 / K 2: all seven bytes of each Ms page participate.  Run 56 from
  // address 00 itself; address 01 must then be fetched from the newly active
  // bank, proving that the swap occurs on the command boundary.
  core_61::enable();
  u8 active_program[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  u8 hidden_program[MK61_EXPANDED_MS_PROGRAM_STEPS] = {};
  for(usize address = 0; address < core_61::program_steps(); address++)
    active_program[address] = (u8) (address % 10U);
  active_program[0] = 0x56;
  active_program[1] = 0x01;
  active_program[70] = 0x50;
  core_61::set_code_page(active_program);
  for(usize address = 0; address < MK61_EXPANDED_MS_PROGRAM_STEPS;
      address++) {
    hidden_program[address] =
        (u8) ((((address + 3U) % 10U) << 4) |
              ((address + 7U) % 10U));
    set_ms_program_byte(address, hidden_program[address]);
  }
  hidden_program[1] = 0x50;
  set_ms_program_byte(1, hidden_program[1]);

  CommandHookProbe program_after = {};
  const core_61::Mk61CommandHookHandle program_after_handle =
      core_61::register_mk61_command_hook(
          0x56, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &program_after);
  check_true("56 AFTER hook registered",
      program_after_handle != core_61::INVALID_MK61_COMMAND_HOOK);
  ProgramBoundaryProbe boundary = {};
  check_true("56 boundary probe installed",
      core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &boundary));
  core_61::set_IP(0);
  press_matrix({2, 9}); // C/P
  for(int i = 0; i < 512 && core_61::is_RUN(); i++) core_61::step();
  check_true("56 program finishes from exchanged bank", core_61::is_CALC());
  check_true("56 next fetch uses exchanged bank",
      boundary.calls >= 2 && boundary.addresses[0] == 0 &&
      boundary.opcodes[0] == 0x56 && boundary.addresses[1] == 1 &&
      boundary.opcodes[1] == 0x50);
  core_61::clear_mk61_program_boundary_hook();

  core_61::get_code_page(code_after);
  bool program_bank_swapped = true;
  bool hidden_bank_swapped = true;
  for(usize address = 0; address < MK61_EXPANDED_MS_PROGRAM_STEPS;
      address++) {
    program_bank_swapped &= code_after[address] == hidden_program[address];
    hidden_bank_swapped &= get_ms_program_byte(address) ==
        active_program[address];
  }
  check_true("56 swaps first 63 program steps", program_bank_swapped);
  check_true("56 moves old program into Ms", hidden_bank_swapped);
  check_true("56 preserves steps 63..111",
      std::memcmp(code_after + MK61_EXPANDED_MS_PROGRAM_STEPS,
                  active_program + MK61_EXPANDED_MS_PROGRAM_STEPS,
                  MK61_EXPANDED_PROGRAM_STEPS -
                      MK61_EXPANDED_MS_PROGRAM_STEPS) == 0);
  check_true("56 hook reports program command",
      program_after.calls == 1 &&
      program_after.last_source == core_61::Mk61CommandSource::PROGRAM &&
      program_after.last_opcode == 0x56 &&
      program_after.last_replacement == 0x56);

  press_k_digit(2); // K OD / K 2
  core_61::get_code_page(code_after);
  bool program_exchange_reversed =
      std::memcmp(code_after, active_program,
                  MK61_EXPANDED_PROGRAM_STEPS) == 0;
  bool hidden_exchange_reversed = true;
  for(usize address = 0; address < MK61_EXPANDED_MS_PROGRAM_STEPS;
      address++) {
    hidden_exchange_reversed &=
        get_ms_program_byte(address) == hidden_program[address];
  }
  check_true("56 is reversible", program_exchange_reversed &&
      hidden_exchange_reversed);
  check_true("56 hook reports keyboard command",
      program_after.calls == 2 &&
      program_after.last_source == core_61::Mk61CommandSource::KEYBOARD);
  check_true("remove 56 AFTER hook",
      core_61::unregister_mk61_command_hook(program_after_handle));

  // The extension is deliberately opt-in: a serial/classic 105-step core
  // retains the authentic inert behavior for both opcodes.
  core_61::set_expanded_program_mode(false);
  core_61::enable();
  u8 classic_program[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  for(usize address = 0; address < core_61::program_steps(); address++)
    classic_program[address] = (u8) (address % 10U);
  classic_program[0] = 0x56;
  classic_program[1] = 0x50;
  u8 classic_data[8][12] = {};
  u8 classic_ms_data[8][12] = {};
  u8 classic_ms_program[56] = {};
  for(usize page = 0; page < 8; page++) {
    for(usize tetrade = 0; tetrade < 12; tetrade++) {
      classic_data[page][tetrade] =
          (u8) ((page + tetrade + 2U) % 10U);
      classic_ms_data[page][tetrade] =
          (u8) ((page * 2U + tetrade + 5U) % 10U);
      ringM[ring_lane_tetrade(page, 0, tetrade)] =
          classic_data[page][tetrade];
      ringM[ring_lane_tetrade(page, 1, tetrade)] =
          classic_ms_data[page][tetrade];
    }
  }
  press_k_digit(1);
  bool classic_55_inert = true;
  for(usize page = 0; page < 8; page++) {
    for(usize tetrade = 0; tetrade < 12; tetrade++) {
      classic_55_inert &=
          ringM[ring_lane_tetrade(page, 0, tetrade)] ==
              classic_data[page][tetrade] &&
          ringM[ring_lane_tetrade(page, 1, tetrade)] ==
              classic_ms_data[page][tetrade];
    }
  }
  check_true("classic 55 remains inert", classic_55_inert);

  core_61::enable();
  core_61::set_code_page(classic_program);
  for(usize address = 0; address < 56; address++) {
    classic_ms_program[address] =
        (u8) ((((address + 1U) % 10U) << 4) |
              ((address + 6U) % 10U));
    set_ms_program_byte(address, classic_ms_program[address]);
  }
  core_61::set_IP(0);
  press_matrix({2, 9});
  for(int i = 0; i < 256 && core_61::is_RUN(); i++) core_61::step();
  core_61::get_code_page(code_after);
  bool classic_56_inert =
      std::memcmp(code_after, classic_program,
                  MK61_CLASSIC_PROGRAM_STEPS) == 0;
  for(usize address = 0; address < 56; address++) {
    classic_56_inert &=
        get_ms_program_byte(address) == classic_ms_program[address];
  }
  check_true("classic 56 remains inert", classic_56_inert);
}

static void test_mk61_command_lengths(void) {
  static const u8 with_operand[] = {
      0x51, 0x53, 0x57, 0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E
  };
  bool all_match = true;
  for(unsigned opcode = 0; opcode < 256; ++opcode) {
    usize expected = 1;
    for(u8 entry : with_operand) if(opcode == entry) expected = 2;
    if(core_61::len_code_command((u8) opcode) != expected) {
      std::fprintf(stderr, "  FAIL opcode %02X: wrong instruction length\n", opcode);
      all_match = false;
    }
  }
  check_true("all 256 MK-61 instruction lengths", all_match);
}

static void test_mk61_command_hooks(void) {
  std::printf("MK-61 user command hook registry:\n");
  core_61::configure_random_seed(false, 1);
  check_true("command registry empty",
      core_61::registered_mk61_command_hook_count() == 0);

  prepare_indirect_registers();
  int order[4] = {};
  int order_count = 0;
  CommandHookProbe replacer = {};
  replacer.replace = true;
  replacer.replacement = 0xD8;
  replacer.try_nested_registration = true;
  replacer.order_tag = 1;
  replacer.order_log = order;
  replacer.order_count = &order_count;
  CommandHookProbe observer = {};
  observer.order_tag = 2;
  observer.order_log = order;
  observer.order_count = &order_count;
  CommandHookProbe after = {};
  CommandHookProbe replacement_target = {};

  const core_61::Mk61CommandHookHandle replace_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &replacer);
  const core_61::Mk61CommandHookHandle observe_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &observer);
  const core_61::Mk61CommandHookHandle after_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &after);
  const core_61::Mk61CommandHookHandle replacement_target_handle =
      core_61::register_mk61_command_hook(
          0xD8, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &replacement_target);
  check_true("four command hooks registered",
      replace_handle != core_61::INVALID_MK61_COMMAND_HOOK &&
      observe_handle != core_61::INVALID_MK61_COMMAND_HOOK &&
      after_handle != core_61::INVALID_MK61_COMMAND_HOOK &&
      replacement_target_handle != core_61::INVALID_MK61_COMMAND_HOOK &&
      core_61::registered_mk61_command_hook_count() == 4);

  const u8 indirect_program[] = {0xD7, 0x50};
  run_program(indirect_program, sizeof(indirect_program));
  check_near("program D7->D8", read_live_x(), 2.2222222, 1e-8);
  check_true("program BEFORE source/opcode",
      replacer.calls == 1 &&
      replacer.last_phase == core_61::Mk61CommandHookPhase::BEFORE_EXECUTE &&
      replacer.last_source == core_61::Mk61CommandSource::PROGRAM &&
      replacer.last_opcode == 0xD7);
  check_true("same-opcode registration order",
      order_count == 2 && order[0] == 1 && order[1] == 2 &&
      observer.last_replacement == 0xD8);
  check_true("replacement not redispatched",
      replacement_target.calls == 0);
  check_true("program AFTER result point",
      after.calls == 1 &&
      after.last_phase == core_61::Mk61CommandHookPhase::AFTER_EXECUTE &&
      after.last_source == core_61::Mk61CommandSource::PROGRAM &&
      after.last_opcode == 0xD7 && after.last_replacement == 0xD8 &&
      after.last_sequence == replacer.last_sequence);
  check_true("nested registration rejected",
      replacer.nested_registration == core_61::INVALID_MK61_COMMAND_HOOK);

  check_true("remove program replacer",
      core_61::unregister_mk61_command_hook(replace_handle));
  check_true("reject stale command handle",
      !core_61::unregister_mk61_command_hook(replace_handle));
  check_true("remove program observer",
      core_61::unregister_mk61_command_hook(observe_handle));
  check_true("remove program after",
      core_61::unregister_mk61_command_hook(after_handle));
  check_true("remove replacement target",
      core_61::unregister_mk61_command_hook(replacement_target_handle));

  prepare_indirect_registers();
  CommandHookProbe keyboard_before = {};
  keyboard_before.replace = true;
  keyboard_before.replacement = 0xD8;
  CommandHookProbe keyboard_after = {};
  const core_61::Mk61CommandHookHandle keyboard_before_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &keyboard_before);
  const core_61::Mk61CommandHookHandle keyboard_after_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &keyboard_after);
  press_kip7();
  check_near("keyboard D7->D8", read_live_x(), 2.2222222, 1e-8);
  check_true("keyboard BEFORE source",
      keyboard_before.calls == 1 &&
      keyboard_before.last_source == core_61::Mk61CommandSource::KEYBOARD);
  check_true("keyboard AFTER source/result",
      keyboard_after.calls == 1 &&
      keyboard_after.last_source == core_61::Mk61CommandSource::KEYBOARD &&
      keyboard_after.last_replacement == 0xD8 &&
      keyboard_after.last_sequence == keyboard_before.last_sequence);
  check_true("remove keyboard BEFORE",
      core_61::unregister_mk61_command_hook(keyboard_before_handle));
  check_true("remove keyboard AFTER",
      core_61::unregister_mk61_command_hook(keyboard_after_handle));

  prepare_indirect_registers();
  CommandHookProbe override = {};
  override.override_x = true;
  const core_61::Mk61CommandHookHandle override_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &override);
  press_kip7();
  check_near("AFTER KIP7 overrides X", read_live_x(), 4.2424242, 1e-8);
  check_true("KIP7 AFTER called once", override.calls == 1);
  prepare_indirect_registers();
  run_program(indirect_program, sizeof(indirect_program));
  check_near("program AFTER KIP7 overrides X", read_live_x(), 4.2424242, 1e-8);
  check_true("program KIP7 AFTER called once", override.calls == 2);
  check_true("remove KIP7 override",
      core_61::unregister_mk61_command_hook(override_handle));
  press_matrix({8, 9});
  press_matrix(digit_key(5));
  check_near("KIP7 override keeps R5", read_live_x(), 1.1111111, 1e-8);
  press_matrix({8, 9});
  press_matrix(digit_key(7));
  check_near("KIP7 override keeps R7", read_live_x(), 5.0, 1e-8);

  prepare_indirect_registers();
  CommandHookProbe no_release = {};
  const core_61::Mk61CommandHookHandle no_release_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &no_release);
  press_matrix_without_explicit_release({10, 9});
  press_matrix_without_explicit_release({8, 9});
  press_matrix_without_explicit_release(digit_key(7));
  check_true("keyboard AFTER without explicit release", no_release.calls == 1);
  check_true("remove no-release hook",
      core_61::unregister_mk61_command_hook(no_release_handle));

  CommandHookProbe one = {};
  CommandHookProbe two = {};
  CommandHookProbe stop = {};
  const core_61::Mk61CommandHookHandle one_handle =
      core_61::register_mk61_command_hook(
          0x01, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &one);
  const core_61::Mk61CommandHookHandle two_handle =
      core_61::register_mk61_command_hook(
          0x02, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &two);
  const core_61::Mk61CommandHookHandle stop_handle =
      core_61::register_mk61_command_hook(
          0x50, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
          &command_hook_probe, &stop);
  const u8 consecutive_program[] = {0x01, 0x02, 0x50};
  run_program(consecutive_program, sizeof(consecutive_program));
  check_true("several opcodes intercepted",
      one.calls == 1 && two.calls == 1 && stop.calls == 1);
  check_true("consecutive command sequences",
      one.last_sequence < two.last_sequence && two.last_sequence < stop.last_sequence);
  check_true("remove opcode 01", core_61::unregister_mk61_command_hook(one_handle));
  check_true("remove opcode 02", core_61::unregister_mk61_command_hook(two_handle));
  check_true("remove opcode 50", core_61::unregister_mk61_command_hook(stop_handle));

  core_61::configure_random_seed(true, 1234567);
  CommandHookProbe capacity_probes[core_61::MK61_COMMAND_HOOK_CAPACITY] = {};
  core_61::Mk61CommandHookHandle capacity_hooks[core_61::MK61_COMMAND_HOOK_CAPACITY] = {};
  bool capacity_ok = true;
  for(usize i = 0; i < core_61::MK61_COMMAND_HOOK_CAPACITY; i++) {
    capacity_hooks[i] = core_61::register_mk61_command_hook(
        (u8) i, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
        &command_hook_probe, &capacity_probes[i]);
    capacity_ok &= capacity_hooks[i] != core_61::INVALID_MK61_COMMAND_HOOK;
  }
  check_true("public command-hook capacity", capacity_ok);
  const core_61::Mk61CommandHookHandle overflow =
      core_61::register_mk61_command_hook(
          0xFF, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &capacity_probes[0]);
  check_true("command-hook capacity enforced",
      overflow == core_61::INVALID_MK61_COMMAND_HOOK);
  check_true("RNG command hook has reserved slot",
      core_61::random_seed_enabled() &&
      core_61::registered_mk61_command_hook_count() ==
          core_61::MK61_COMMAND_HOOK_CAPACITY);
  core_61::configure_random_seed(false, 1);
  for(core_61::Mk61CommandHookHandle handle : capacity_hooks) {
    check_true("command capacity unregister",
        core_61::unregister_mk61_command_hook(handle));
  }
  check_true("command registry cleanup",
      core_61::registered_mk61_command_hook_count() == 0);
}

static void test_rom_command_hooks(void) {
  std::printf("ROM command hook registry:\n");
  core_61::configure_random_seed(false, 1);
  check_true("hook registry empty", core_61::registered_rom_command_hook_count() == 0);

  // Используем адрес команды IK1306 с тем же словом ПЗУ, что и по адресу 00.
  // Так тест проверяет настоящую подстановку, не меняя поведение сброса.
  u8 ik1306_alias = 0;
  const u32 command_00 = core_61::rom_command_instruction(core_61::RomChip::IK1306, 0);
  for(u16 address = 1; address <= 0xFF; address++) {
    if(core_61::rom_command_instruction(core_61::RomChip::IK1306, (u8) address) == command_00) {
      ik1306_alias = (u8) address;
      break;
    }
  }
  check_true("ROM alias found", ik1306_alias != 0);

  RomHookProbe ik1302 = {};
  RomHookProbe ik1303 = {};
  RomHookProbe replacer = {};
  replacer.replace = true;
  replacer.replacement = ik1306_alias;
  RomHookProbe observer = {};

  const core_61::RomCommandHookHandle hook_1302 = core_61::register_rom_command_hook(
      core_61::RomChip::IK1302, 0, &rom_hook_probe, &ik1302);
  const core_61::RomCommandHookHandle hook_1303 = core_61::register_rom_command_hook(
      core_61::RomChip::IK1303, 0, &rom_hook_probe, &ik1303);
  const core_61::RomCommandHookHandle hook_replace = core_61::register_rom_command_hook(
      core_61::RomChip::IK1306, 0, &rom_hook_probe, &replacer);
  const core_61::RomCommandHookHandle hook_observe = core_61::register_rom_command_hook(
      core_61::RomChip::IK1306, 0, &rom_hook_probe, &observer);

  check_true("four hooks registered",
      hook_1302 != core_61::INVALID_ROM_COMMAND_HOOK &&
      hook_1303 != core_61::INVALID_ROM_COMMAND_HOOK &&
      hook_replace != core_61::INVALID_ROM_COMMAND_HOOK &&
      hook_observe != core_61::INVALID_ROM_COMMAND_HOOK &&
      core_61::registered_rom_command_hook_count() == 4);

  core_61::enable();
  check_true("different commands fire", ik1302.calls > 0 && ik1303.calls > 0);
  check_true("same command chains", replacer.calls > 0 && observer.calls > 0);
  check_true("registration order", observer.last_replacement == ik1306_alias);
  check_true("hook context arrays",
      ik1302.arrays_present && ik1303.arrays_present &&
      replacer.arrays_present && observer.arrays_present);
  check_true("original address stable",
      replacer.last_address == 0 && observer.last_address == 0);

  check_true("unregister one", core_61::unregister_rom_command_hook(hook_1302));
  check_true("reject stale handle", !core_61::unregister_rom_command_hook(hook_1302));
  ik1302.calls = 0;
  ik1303.calls = 0;
  core_61::enable();
  check_true("removed hook stays off", ik1302.calls == 0);
  check_true("other hook stays on", ik1303.calls > 0);

  check_true("remove IK1303", core_61::unregister_rom_command_hook(hook_1303));
  check_true("remove replacer", core_61::unregister_rom_command_hook(hook_replace));
  check_true("remove observer", core_61::unregister_rom_command_hook(hook_observe));
  check_true("registry empty again", core_61::registered_rom_command_hook_count() == 0);

  RomHookProbe capacity_probes[core_61::ROM_COMMAND_HOOK_CAPACITY] = {};
  core_61::RomCommandHookHandle capacity_hooks[core_61::ROM_COMMAND_HOOK_CAPACITY] = {};
  bool capacity_ok = true;
  for(usize i = 0; i < core_61::ROM_COMMAND_HOOK_CAPACITY; i++) {
    capacity_hooks[i] = core_61::register_rom_command_hook(
        core_61::RomChip::IK1302, (u8) i, &rom_hook_probe, &capacity_probes[i]);
    capacity_ok &= capacity_hooks[i] != core_61::INVALID_ROM_COMMAND_HOOK;
  }
  check_true("public hook capacity", capacity_ok);
  const core_61::RomCommandHookHandle overflow = core_61::register_rom_command_hook(
      core_61::RomChip::IK1303, 0, &rom_hook_probe, &ik1303);
  check_true("capacity enforced", overflow == core_61::INVALID_ROM_COMMAND_HOOK);
  core_61::configure_random_seed(true, 1234567);
  check_true("RNG reserved slot", core_61::random_seed_enabled() &&
      core_61::registered_rom_command_hook_count() == core_61::ROM_COMMAND_HOOK_CAPACITY);
  core_61::configure_random_seed(false, 1);
  for(core_61::RomCommandHookHandle handle : capacity_hooks) {
    check_true("capacity unregister", core_61::unregister_rom_command_hook(handle));
  }
  check_true("capacity cleanup", core_61::registered_rom_command_hook_count() == 0);
}

static void test_pure_helpers(void) {
  std::printf("pure helpers vs <math.h>:\n");
  const double xs[] = {3.14, -3.14, 2.5, -2.5, 0.0, 7.0, -7.0, 123.456, -0.001};
  for(double x : xs) {
    check_near("floor", mk_math::floor(x), std::floor(x), 1e-12);
    check_near("ceil", mk_math::ceil(x), std::ceil(x), 1e-12);
    check_near("trunc", mk_math::trunc(x), std::trunc(x), 1e-12);
    check_near("fabs", mk_math::fabs(x), std::fabs(x), 1e-12);
  }
  check_near("pow10_int+3", mk_math::pow10_int(3), 1000.0, 1e-12);
  check_near("pow10_int-2", mk_math::pow10_int(-2), 0.01, 1e-12);
  check_true("pow10_int max", mk_math::is_inf(mk_math::pow10_int(INT_MAX)));
  check_true("pow10_int min", mk_math::pow10_int(INT_MIN) == 0.0);
  check_true("log10_floor 100", mk_math::log10_floor(100.0) == 2);
  check_true("log10_floor 0.01", mk_math::log10_floor(0.01) == -2);
  check_true("log10_floor 5", mk_math::log10_floor(5.0) == 0);
  check_true("log10_floor 0.5", mk_math::log10_floor(0.5) == -1);

  const char* endp = nullptr;
  check_near("atof int", mk_math::atof("123"), 123.0, 1e-9);
  check_near("atof frac", mk_math::atof("3.14159"), 3.14159, 1e-9);
  check_near("atof sci", mk_math::atof("-1.5e3"), -1500.0, 1e-9);
  check_near("atof huge int", mk_math::atof("123456789012345678901"), 1.2345678901234568e20, 1e-15);
  check_near("atof leading 0", mk_math::atof("0.00000000000000000000125"), 1.25e-21, 1e-15);
  check_true("atof equivalent register one",
             mk_math::atof("1.0000000e+00") == mk_math::atof("1"));
  check_true("atof equivalent register fraction",
             mk_math::atof("0.1000000e+00") == mk_math::atof("0.1"));
  check_true("atof equivalent register eighty",
             mk_math::atof("8.0000000e+01") == mk_math::atof("80"));
  check_true("atof overflow", mk_math::is_inf(mk_math::atof("1e999999")));
  check_true("atof underflow", mk_math::atof("1e-999999") == 0.0);
  check_true("atof zero huge", mk_math::atof("0e999999") == 0.0);
  double v = mk_math::strtod("42.5abc", &endp);
  check_near("strtod value", v, 42.5, 1e-9);
  check_true("strtod endptr", endp != nullptr && *endp == 'a');
  check_true("trunc NaN", mk_math::is_nan(mk_math::trunc(__builtin_nan(""))));
  check_true("floor +Inf", mk_math::is_inf(mk_math::floor(__builtin_huge_val())));
  check_true("pow10 subnormal", mk_math::pow10_int(-309) > 0.0);
  check_true("log10 invalid", mk_math::log10_floor(0.0) == 0);

  const char* huge_end = nullptr;
  const double huge = mk_math::strtod("1e999999999999999999999", &huge_end);
  check_true("strtod huge", std::isinf(huge));
  check_true("strtod huge end", huge_end != nullptr && *huge_end == 0);
  check_true("strtod zero huge", mk_math::atof("0e999999999999999999999") == 0.0);
  check_true("strtod denormal", mk_math::atof("4.940656458e-324") == std::numeric_limits<double>::denorm_min());
  check_near("strtod 20 digits", mk_math::strtod("12345678901234567890", nullptr), 1.2345678901234567e19, 1e-15);
  check_near("strtod long fraction", mk_math::atof("0.1234567890123456789012345"),
             0.12345678901234568, 1e-15);
}

static void test_transcendental(void) {
  std::printf("CORE transcendental vs libm (tol 1e-6):\n");
  const double tol = 1e-6;

  // The Flash-only test build does not run the SRAM-cache test which happens
  // to initialize the calculator.  Keep this test independent from build
  // options: eval_unary() deliberately refuses to snapshot an uninitialized
  // core whose internal table/ring pointers are still null.
  core_61::enable();

  check_near("sin(1)",   mk_math::sin(1.0),   std::sin(1.0),   tol);
  check_near("sin(-0.7)",mk_math::sin(-0.7),  std::sin(-0.7),  tol);
  check_near("cos(1)",   mk_math::cos(1.0),   std::cos(1.0),   tol);
  check_near("cos(2)",   mk_math::cos(2.0),   std::cos(2.0),   tol);
  check_near("tan(0.5)", mk_math::tan(0.5),   std::tan(0.5),   tol);
  check_near("asin(.5)", mk_math::asin(0.5),  std::asin(0.5),  tol);
  check_near("acos(.5)", mk_math::acos(0.5),  std::acos(0.5),  tol);
  check_near("atan(.5)", mk_math::atan(0.5),  std::atan(0.5),  tol);
  check_near("ln(2)",    mk_math::ln(2.0),    std::log(2.0),   tol);
  check_near("ln(10)",   mk_math::ln(10.0),   std::log(10.0),  tol);
  check_near("log10(100)",mk_math::log10(100.0), std::log10(100.0), tol);
  check_near("exp(1)",   mk_math::exp(1.0),   std::exp(1.0),   tol);
  check_near("exp(-2)",  mk_math::exp(-2.0),  std::exp(-2.0),  tol);
  check_near("sqrt(2)",  mk_math::sqrt(2.0),  std::sqrt(2.0),  tol);
  check_near("sqrt(1024)",mk_math::sqrt(1024.0), 32.0,         tol);

  check_near("pow(2,10)", mk_math::pow(2.0, 10.0), 1024.0,      tol);
  check_near("pow(1.5,3)",mk_math::pow(1.5, 3.0),  std::pow(1.5, 3.0), tol);
  check_near("pow(4,0.5)",mk_math::pow(4.0, 0.5),  2.0,         tol);
  check_near("pow(x,0)",  mk_math::pow(7.0, 0.0),  1.0,         tol);
  check_near("pow(-2,3)", mk_math::pow(-2.0, 3.0), -8.0,        tol);

  check_true("sqrt domain", mk_math::is_nan(mk_math::sqrt(-4.0)));
  check_true("ln domain", mk_math::is_nan(mk_math::ln(-1.0)));
  check_true("asin domain", mk_math::is_nan(mk_math::asin(2.0)));
  check_true("input overflow", mk_math::is_nan(mk_math::sin(1e100)));
  check_true("non-finite input", mk_math::is_nan(mk_math::cos(__builtin_huge_val())));
}

static void test_authentic_core_smoke(void) {
  std::printf("authentic ROM/core arithmetic smoke:\n");
  core_61::set_expanded_program_mode(false);
  core_61::enable();
  MK61Emu_SetAngleUnit(DEGREE);

  const MatrixKey key_2 = {4, 1};
  const MatrixKey key_3 = {5, 1};
  const MatrixKey key_enter = {11, 8};
  const MatrixKey key_add = {2, 8};
  press_matrix(key_2);
  press_matrix(key_enter);
  press_matrix(key_3);
  press_matrix(key_add);
  check_near("2 ENTER 3 +", read_live_x(), 5.0, 1e-8);
}

static void test_virtual_call_rom_addressing(void) {
  std::printf("virtual calls use ROM local address conversion:\n");
  static const struct { u8 size; u8 bytes[4]; } expressions[] = {
      {1,{0x20}}, {2,{0x20,0x22}}, {3,{0x20,0x20,0x24}},
      {3,{0x20,0x22,0x22}}, {4,{0x20,0x22,0x22,0x22}},
      {2,{0x20,0x15}}, {2,{0x20,0x17}}, {3,{0x0D,0x20,0x11}},
      {1,{0x0D}},
  };
  unsigned checked=0;
  bool correct=true;
  for(const auto& expression : expressions) {
    for(u8 reg : {0,3,4,6,7,14}) {
      // Zero in a non-counter register would jump back to our entry jump.
      if(expression.bytes[0]==0x0D && expression.size==1 && reg>=7)continue;
      u8 code[105];std::memset(code,0x52,sizeof(code));
      code[0]=0x51;code[1]=0x40;
      usize pc=40;code[pc++]=4;code[pc++]=2;
      std::memcpy(code+pc,expression.bytes,expression.size);pc+=expression.size;
      code[pc++]=0x40+reg;code[pc++]=0x0A;code[pc++]=0x4D;
      code[pc++]=0xA0+reg;code[pc++]=0x0A;code[pc++]=0x50;
      char expected[6][15]={};
      core_61::set_expanded_program_mode(false);core_61::enable();
      run_program(code,sizeof(code));
      for(int r=0;r<5;r++)read_stack_register((stack)r,expected[r],SYMBOLS);
      MK61Emu_ReadRegister(reg,expected[5],SYMBOLS);
      correct &= core_61::is_CALC() && !core_61::has_error();
      for(u8 bank : {0,3}) {
        core_61::set_expanded_program_mode(true);core_61::enable();
        core_61::clear_extended_program_banks();
        if(bank==0)run_program(code,sizeof(code));
        else {
          for(usize i=0;i<sizeof(code);i++)
            correct &= core_61::write_absolute_program(bank*112+i,code[i]);
          const u8 entry[]={0x1F,0x51,0x03,0x36}; // bank 3, local 00
          run_program(entry,sizeof(entry));
        }
        bool equal=core_61::is_CALC() && !core_61::has_error() &&
            !core_61::extended_program_error() && core_61::active_program_bank()==bank;
        for(int r=0;r<6;r++) {
          char actual[15]={};
          if(r<5)read_stack_register((stack)r,actual,SYMBOLS);
          else MK61Emu_ReadRegister(reg,actual,SYMBOLS);
          equal &= std::memcmp(actual,expected[r],15)==0;
        }
        if(!equal)std::printf("  expr=%lu reg=%X bank=%u X=%.8g\n",
            (unsigned long)(&expression-expressions),reg,bank,read_live_x());
        correct &= equal;checked++;
      }
    }
  }
  check_true("104 fractional/negative/large/zero selectors match ROM stack and register",correct && checked==104);

  bool dark_correct=true;
  for(u8 target=0xF9;target<=0xFF && target>=0xF9;target++) {
    for(bool indirect : {false,true}) {
      char expected[5][15]={};
      for(int profile=0;profile<3;profile++) {
        const bool expanded=profile!=0;const u8 bank=profile==2?3:0;
        core_61::set_expanded_program_mode(expanded);core_61::enable();
        core_61::clear_extended_program_banks();
        set_register_integer(7,target); // replace the mantissa with raw 00...F9/FA/...
        const usize base=7*MK61_MEMORY_PAGE_TETRADES;
        for(usize i=0;i<8;i++)ringM[base+21-i*3]=0;
        ringM[base+3]=target>>4;ringM[base]=target&15;
        ringM[base+27]=7;ringM[base+30]=0;
        u8 page[core_61::CODE_PAGE_BUFFER_SIZE];std::memset(page,0x52,sizeof(page));
        for(int i=47;i<=53;i++)page[i]=0x22;
        page[78]=7;page[79]=0x4D;page[80]=indirect?0xA7:0x53;
        usize end=81;if(!indirect)page[end++]=target;
        page[end++]=0x0A;page[end]=0x50;
        if(bank==0) {
          core_61::set_code_page(page);core_61::set_IP(78);
          press_matrix({2,9});
          for(int i=0;i<256 && core_61::is_RUN();i++)core_61::step();
        } else {
          for(usize i=0;i<112;i++)
            dark_correct &= core_61::write_absolute_program(bank*112+i,page[i]);
          const u8 entry[]={0x1F,0x51,0x04,0x14}; // bank 3, local 78
          run_program(entry,sizeof(entry));
        }
        bool equal=core_61::is_CALC() && !core_61::has_error() &&
            !core_61::extended_program_error() && core_61::active_program_bank()==bank;
        for(int r=0;r<5;r++) {
          char actual[15]={};read_stack_register((stack)r,actual,SYMBOLS);
          if(profile==0)std::memcpy(expected[r],actual,15);
          else equal &= std::memcmp(actual,expected[r],15)==0;
        }
        equal &= std::fabs(read_live_x()-49.0)<1e-8;
        if(!equal)std::printf("  dark=%02X indirect=%d profile=%d X=%.8g\n",target,indirect,profile,read_live_x());
        dark_correct &= equal;
      }
    }
  }
  check_true("28 direct/indirect dark calls wrap then return in banks 0/3",dark_correct);
  core_61::set_expanded_program_mode(false);
}

static void test_virtual_return_x2(void) {
  std::printf("virtual returns preserve ROM X2 restoration:\n");
  static const struct { u8 size; u8 bytes[6]; } expressions[] = {
      {4,{7,0x0E,8,0x10}},       // 15, while X2 still contains 8
      {5,{1,9,0x0E,7,0x11}},    // subtraction
      {4,{2,0x0E,3,0x12}},       // multiplication
      {3,{8,1,0x21}},            // square root
      {5,{0,0x0E,1,9,0x11}},    // negative result
      {5,{1,0,0x0E,2,0x13}},    // division
      {4,{3,0x0E,3,0x11}},       // zero
  };
  static const u8 restores[] = {0x0A,0x0B,0x0C}; // dot, sign, exponent
  bool correct = true;
  for(const auto& expression : expressions) {
    for(u8 restore : restores) {
      for(bool nested : {false,true}) {
        char expected[5][15] = {};
        u8 code[97]; std::memset(code,0x50,sizeof(code));
        std::memcpy(code,expression.bytes,expression.size);
        code[expression.size] = 0x53; code[expression.size+1] = 0x90;
        code[expression.size+2] = restore;
        if(restore == 0x0C) code[expression.size+3] = 1;
        code[90] = nested ? 0x53 : 0x52;
        if(nested) {code[91]=0x95;code[92]=0x52;code[95]=0x22;code[96]=0x52;}
        core_61::set_expanded_program_mode(false);core_61::enable();
        run_program(code,sizeof(code));
        for(int reg=0;reg<5;reg++)
          read_stack_register((stack)reg,expected[reg],SYMBOLS);
        correct &= core_61::is_CALC() && !core_61::has_error();
        for(bool far : {false,true}) {
          for(bool indirect : {false,true}) {
            core_61::set_expanded_program_mode(true);core_61::enable();
            core_61::clear_extended_program_banks();
            const u16 target = far ? 250 : 90;
            set_register_integer(7,target);
            std::memset(code,0x50,sizeof(code));
            std::memcpy(code,expression.bytes,expression.size);
            usize pc=expression.size;
            if(far)code[pc++]=0x1F;
            code[pc++]=indirect ? 0xA7 : 0x53;
            if(!indirect) {
              if(far)code[pc++]=0x02;
              code[pc++]=far ? 0x50 : 0x90;
            }
            code[pc++]=restore;
            if(restore==0x0C)code[pc++]=1;
            if(far) {
              core_61::write_absolute_program(250,nested?0x53:0x52);
              if(nested) {
                core_61::write_absolute_program(251,0x31); // local 31 = 255
                core_61::write_absolute_program(252,0x52);
                core_61::write_absolute_program(255,0x22);
                core_61::write_absolute_program(256,0x52);
              }
            } else {
              code[90]=nested?0x53:0x52;
              if(nested){code[91]=0x95;code[92]=0x52;code[95]=0x22;code[96]=0x52;}
            }
            run_program(code,sizeof(code));
            bool equal=core_61::is_CALC() && !core_61::has_error() &&
                !core_61::extended_program_error() && core_61::active_program_bank()==0;
            for(int reg=0;reg<5;reg++) {
              char actual[15]={};read_stack_register((stack)reg,actual,SYMBOLS);
              equal &= std::memcmp(actual,expected[reg],15)==0;
            }
            if(!equal)std::printf("  expr=%lu restore=%02X nested=%d far=%d indirect=%d X=%.8g\n",
                (unsigned long)(&expression-expressions),restore,nested,far,indirect,read_live_x());
            correct &= equal;
          }
        }
      }
    }
  }
  check_true("168 near/far/direct/indirect returns match ROM X/Y/Z/T/X1 after X2 restore",correct);
  for(bool expanded : {false,true}) {
    core_61::set_expanded_program_mode(expanded);core_61::enable();
    core_61::clear_extended_program_banks();
    // 10^100 is still legal before synchronization; returning must normalize
    // it and report the same overflow as an ordinary ROM return.
    const u8 overflow[]={5,0,0x15,0x22,0x53,0x09,0x50,0x50,0x50,0x52};
    run_program(overflow,sizeof(overflow));
    check_true(expanded ? "virtual return normalizes overflow" : "ROM return normalizes overflow",
        core_61::is_CALC() && core_61::has_error() && !core_61::extended_program_error());
  }
  core_61::set_expanded_program_mode(false);
}

static void test_far_condition_writeback(void) {
  std::printf("far conditions immediately after arithmetic:\n");
  static const struct { u8 size; u8 bytes[10]; } expressions[] = {
      {5,{0,0x0E,1,9,0x11}},       // 0-19: sign is late at prefix prefetch
      {6,{1,9,0x0E,1,9,0x11}},    // zero after subtraction
      {5,{1,9,0x0E,0,0x11}},      // positive subtraction
      {6,{0,0x0E,1,9,0x11,0x0B}}, // sign change
      {6,{0,0x0E,1,9,0x11,0x31}}, // absolute value
      {5,{2,0x0B,0x0E,3,0x12}},   // negative product
      {4,{2,0x0E,3,0x13}},        // fractional quotient
      {4,{0,0x0A,9,0x34}},        // integer part becomes zero
      {3,{1,9,0x22}},             // square
      {3,{8,1,0x21}},             // square root
  };
  static const u8 conditions[]={0x57,0x59,0x5C,0x5E};
  static const u8 indirect[]={0x77,0x97,0xC7,0xE7};
  bool correct=true;
  for(const auto& expression:expressions) {
    for(usize condition=0;condition<4;condition++) {
      char expected[5][15]={};
      core_61::set_expanded_program_mode(true);core_61::enable();
      core_61::clear_extended_program_banks();
      u8 code[72];std::memset(code,0x50,sizeof(code));
      std::memcpy(code,expression.bytes,expression.size);
      code[expression.size]=conditions[condition];
      code[expression.size+1]=0x70;
      run_program(code,sizeof(code));
      const bool taken=core_61::get_IP()==71;
      for(int reg=0;reg<5;reg++)read_stack_register((stack)reg,expected[reg],SYMBOLS);
      for(bool use_indirect:{false,true}) {
        core_61::enable();core_61::clear_extended_program_banks();
        set_register_integer(7,250);
        core_61::write_absolute_program(250,0x50);
        std::memset(code,0x50,sizeof(code));
        std::memcpy(code,expression.bytes,expression.size);
        code[expression.size]=0x1F;
        code[expression.size+1]=use_indirect?indirect[condition]:conditions[condition];
        if(!use_indirect)code[expression.size+2]=0x02;
        run_program(code,sizeof(code));
        bool equal=core_61::is_CALC() && !core_61::extended_program_error() &&
            core_61::active_program_bank()==(taken?2:0);
        for(int reg=0;reg<5;reg++) {
          char actual[15]={};read_stack_register((stack)reg,actual,SYMBOLS);
          equal=equal && std::memcmp(actual,expected[reg],15)==0;
        }
        if(!equal)std::printf("  expression=%lu condition=%02X indirect=%d bank=%u X=%.8g\n",
            (unsigned long)(&expression-expressions),conditions[condition],use_indirect,
            core_61::active_program_bank(),read_live_x());
        correct=correct&&equal;
      }
    }
  }
  check_true("80 direct/indirect arithmetic predicates match native ROM and full stack",correct);
}

static void test_far_loop_x2(void) {
  std::printf("far loops preserve ROM X2 on exit and on taken branches:\n");
  static const struct { u8 size; u8 bytes[6]; } expressions[] = {
      {4,{7,0x0E,8,0x10}},
      {3,{8,1,0x21}},
      {5,{0,0x0E,1,9,0x11}},
      {4,{9,0x0E,2,0x13}},
      {4,{3,0x0E,3,0x11}},
      {4,{2,0x0E,3,0x12}},
      {4,{5,0,0x15,0x22}}, // normalization of 10^100 also matches the ROM
  };
  static const u8 loops[]={0x58,0x5A,0x5B,0x5D};
  static const u8 counters[]={2,3,1,0};
  bool correct=true;
  core_61::set_expanded_program_mode(true);
  for(const auto& expression:expressions) for(u8 loop=0;loop<4;++loop)
    for(u8 count:{1,2,3}) for(u8 restore:{0x0A,0x0B,0x0C}) for(bool seam:{false,true}) {
      if(seam && &expression!=expressions)continue;
      char expected[5][15]={}, expected_counter[15]={};
      bool expected_error=false;
      for(bool far:{false,true}) {
        core_61::enable();core_61::clear_extended_program_banks();
        set_register_integer(counters[loop],count);
        u8 code[core_61::CODE_PAGE_BUFFER_SIZE];std::memset(code,0x50,sizeof(code));
        u16 pc=far && seam ? 111U-expression.size : 0;
        if(pc) {
          code[0]=0x1F;code[1]=0x51;code[2]=u8(pc/100);
          code[3]=u8(((pc/10)%10)*16+pc%10);
        }
        auto emit=[&](u8 opcode) {
          if(pc<112)code[pc]=opcode;
          else correct=core_61::write_absolute_program(pc,opcode)&&correct;
          ++pc;
        };
        for(u8 i=0;i<expression.size;++i)emit(expression.bytes[i]);
        if(far)emit(0x1F);
        emit(loops[loop]);
        if(far)emit(0x02);
        emit(far?0x50:0x70);
        emit(restore);
        if(restore==0x0C)emit(1);
        emit(0x50);
        if(far) {
          core_61::write_absolute_program(250,restore);
          core_61::write_absolute_program(251,restore==0x0C?1:0x50);
          core_61::write_absolute_program(252,0x50);
        } else {
          code[70]=restore;
          if(restore==0x0C)code[71]=1;
        }
        correct=run_program(code,sizeof(code),far)&&correct;
        char actual_counter[15]={};
        MK61Emu_ReadRegister(counters[loop],actual_counter,SYMBOLS);
        if(!far) {
          expected_error=core_61::has_error();
          std::memcpy(expected_counter,actual_counter,15);
        }
        bool equal=core_61::is_CALC() && !core_61::extended_program_error() &&
            core_61::has_error()==expected_error &&
            std::memcmp(actual_counter,expected_counter,15)==0;
        for(int reg=0;reg<5;++reg) {
          char actual[15]={};read_stack_register((stack)reg,actual,SYMBOLS);
          if(!far)std::memcpy(expected[reg],actual,15);
          else equal=equal && std::memcmp(actual,expected[reg],15)==0;
        }
        if(!equal)std::printf("  expr=%lu loop=%02X count=%u restore=%02X far=%d seam=%d X=%.8g counter='%s'/'%s' error=%d/%d\n",
            (unsigned long)(&expression-expressions),loops[loop],count,restore,far,seam,read_live_x(),
            actual_counter,expected_counter,core_61::has_error(),expected_error);
        correct=correct&&equal;
      }
    }
  check_true("288 far FL variants match ROM counters, full stack and input latches across context resumes/banks",correct);
  // A second far iteration must accept the ROM's denormalized counter word.
  core_61::enable();core_61::clear_extended_program_banks();
  set_register_integer(0,3);
  const u8 repeat[]={0x1F,0x5D,0x00,0x00,0x50};
  check_true("far loop resumes from its own ROM counter representation",
      run_program(repeat,sizeof(repeat),true) && core_61::is_CALC() &&
      !core_61::extended_program_error() && read_register_decimal(0)==1);
}

static void test_display_strobe_writeback(void) {
  std::printf("display strobe immediately after arithmetic:\n");
  static const struct { u8 size; u8 bytes[8]; double result; } expressions[] = {
      {3,{8,1,0x21},9},                 // sqrt used to publish 81
      {5,{9,0x0E,2,0x13,0x34},4},      // INT used to reject the transient 4.5
      {5,{0,0x0E,1,9,0x11},-19},       // transient +19 must not become a mask
      {6,{1,9,0x0E,1,9,0x11},0},
      {5,{1,9,0x0E,0,0x11},19},
      {4,{2,0x0E,3,0x12},6},
      {4,{9,0x0E,3,0x13},3},
      {2,{4,0x22},16},
      {4,{1,0x0E,9,0x10},10},
      {3,{2,5,5},255},
      {3,{2,5,6},256},
      {4,{9,0x0E,2,0x13},4.5},
  };
  struct Result {
    char stack_values[5][15];
    char indicator[INDICATOR_STRING_LENGTH];
    u8 frame[12];
    u8 cursor;
    bool error;
  };
  bool correct=true, resumable=true;
  core_61::set_expanded_program_mode(true);
  for(const auto& expression:expressions) for(bool segmented:{false,true})
    for(bool seam:{false,true}) {
      Result reference={};
      // A real ROM NOP provides the reference write-back barrier. The direct
      // strobe must have the same result, without a NOP in the user's program.
      for(bool barrier:{true,false}) {
        core_61::enable();core_61::clear_extended_program_banks();
        u8 code[112];std::memset(code,0x50,sizeof(code));
        u16 address=seam ? 111U-4U-expression.size-(barrier?1U:0U) : 0;
        if(seam) {
          code[0]=0x1F;code[1]=0x51;code[2]=u8(address/100);
          code[3]=u8(((address/10)%10)*16+address%10);
        }
        auto emit=[&](u8 opcode) {
          if(address<112)code[address]=opcode;
          else correct=core_61::write_absolute_program(address,opcode)&&correct;
          ++address;
        };
        emit(0x2F);emit(0x50);emit(0x2F);emit(segmented?0x2A:0x30);
        for(u8 i=0;i<expression.size;++i)emit(expression.bytes[i]);
        if(barrier)emit(0x54);
        emit(0x2F);emit(0x0E);emit(0x50);
        resumable=run_program(code,sizeof(code),!barrier)&&resumable;
        Result result={};
        for(int r=0;r<5;++r)
          read_stack_register((stack)r,result.stack_values[r],SYMBOLS);
        (void)core_61::update_indicator(result.indicator,SYMBOLS);
        if(segmented)std::memcpy(result.frame,core_61::segment_display_frame(),12);
        result.cursor=core_61::extended_display_cursor();
        result.error=core_61::extended_program_error();
        const bool invalid=segmented && (expression.result<0 ||
            expression.result>255 || std::floor(expression.result)!=expression.result);
        bool equal=core_61::is_CALC() && result.error==invalid &&
            read_live_x()==expression.result;
        if(segmented)equal=equal && result.cursor==(invalid?0:1) &&
            result.frame[0]==(invalid?0:u8(expression.result));
        if(barrier)reference=result;
        else equal=equal && result.error==reference.error &&
            result.cursor==reference.cursor &&
            std::memcmp(result.frame,reference.frame,12)==0 &&
            std::memcmp(result.stack_values,reference.stack_values,sizeof(result.stack_values))==0 &&
            (segmented || std::strcmp(result.indicator,reference.indicator)==0);
        if(!equal)std::printf("  expression=%lu segmented=%d seam=%d barrier=%d X=%.8g mask=%u error=%d\n",
            (unsigned long)(&expression-expressions),segmented,seam,barrier,
            read_live_x(),result.frame[0],result.error);
        correct=correct&&equal;
      }
    }
  check_true("48 numeric/segment arithmetic strobes match the ROM barrier and full stack",correct);
  check_true("pending strobes survive context save/restore, including bank seams",resumable);
}

static void test_far_ms_exchange(void) {
  std::printf("far Ms exchange 1F 56 bank:\n");
  struct ExchangeProbe {
    u8 bank, calls;
    u8 program[112], ms[63];
    double registers[16], x;
    char stack_before[5][15];
    bool stack_ok;
  };
  bool matrix_ok = true;
  // Every full bank and arbitrary byte patterns, including non-BCD nibbles.
  // Run either one exchange or a pair; keep executing above the 63 bytes.
  for(u8 bank = 0; bank <= 88; ++bank) for(bool pair : {false, true}) {
    bool case_ok = true;
    core_61::set_expanded_program_mode(true);
    core_61::enable();
    core_61::clear_extended_program_banks();
    u8 page[core_61::CODE_PAGE_BUFFER_SIZE] = {};
    u8 original[112] = {}, hidden[63] = {};
    for(usize i = 0; i < 112; ++i) {
      original[i] = (u8) (i * 37U + bank);
      // A RUN with Ms used as a numeric page needs ordinary numeric words.
      // Raw code/hex Ms contents are also checked by the single exchange.
      if(pair && i < 63) {
        const usize slot = i % 7;
        original[i] = slot == 0 || slot >= 5 ? 0 :
            (u8) (((i % 10) << 4) | ((i + bank) % 10));
      }
    }
    for(usize i = 0; i < 63; ++i) {
      hidden[i] = (u8) (i * 73U + 11U);
      set_ms_program_byte(i, hidden[i]);
    }
    std::memset(page, 0x50, 112);
    if(bank == 0) std::memcpy(page, original, 112);
    page[0] = 0x51; page[1] = 0x80;
    page[80] = 0x1F; page[81] = 0x56; page[82] = bank;
    page[83] = pair ? 0x1F : 0x50;
    page[84] = 0x56; page[85] = bank; page[86] = 0x50;
    if(bank == 0) std::memcpy(original, page, 112);
    else for(usize i = 0; i < 112; ++i)
      case_ok &= core_61::write_absolute_program(bank * 112U + i, original[i]);
    for(u8 reg = 0; reg < 16; ++reg) set_register_integer(reg, 1234U + reg);
    for(u8 reg = 0; reg < 5; ++reg) {
      const core_61::bcd_value value = {0x11111111U * (reg + 1U), 0};
      core_61::set_stack_register((stack) reg, &value);
    }
    set_x_bcd(0x00001234U);
    ExchangeProbe probe = {}; probe.bank = bank; probe.stack_ok = true;
    const auto before = core_61::register_mk61_command_hook(
        0x1F, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
        [](core_61::Mk61CommandHookContext&, void* data) {
          auto& result = *static_cast<ExchangeProbe*>(data);
          for(u8 reg = 0; reg < 5; ++reg)
            read_stack_register((stack) reg, result.stack_before[reg], SYMBOLS);
        }, &probe);
    const auto hook = core_61::register_mk61_command_hook(
        0x1F, core_61::Mk61CommandHookPhase::AFTER_EXECUTE,
        [](core_61::Mk61CommandHookContext&, void* data) {
          auto& result = *static_cast<ExchangeProbe*>(data);
          ++result.calls;
          for(u16 i = 0; i < 112; ++i)
            core_61::read_absolute_program(result.bank * 112U + i, result.program[i]);
          for(u16 i = 0; i < 63; ++i) result.ms[i] = get_ms_program_byte(i);
          for(u8 reg = 0; reg < 16; ++reg) result.registers[reg] = read_register_decimal(reg);
          result.x = read_live_x();
          char after[5][15] = {};
          for(u8 reg = 0; reg < 5; ++reg)
            read_stack_register((stack) reg, after[reg], SYMBOLS);
          result.stack_ok &= std::memcmp(after, result.stack_before, sizeof(after)) == 0;
        }, &probe);
    case_ok &= before != core_61::INVALID_MK61_COMMAND_HOOK &&
        hook != core_61::INVALID_MK61_COMMAND_HOOK && run_program(page, 112, true);
    case_ok &= core_61::unregister_mk61_command_hook(hook);
    case_ok &= core_61::unregister_mk61_command_hook(before);
    case_ok &= probe.calls == (pair ? 2 : 1) && probe.stack_ok && !core_61::extended_program_error() &&
        core_61::active_program_bank() == 0 && std::fabs(probe.x - 4.321) < 1e-8;
    for(u8 reg = 0; reg < 16; ++reg)
      case_ok &= probe.registers[reg] == 1234U + reg;
    for(usize i = 0; i < 112; ++i) {
      case_ok &= probe.program[i] == (i < 63 && !pair ? hidden[i] : original[i]);
      if(i < 63) case_ok &= probe.ms[i] == (pair ? hidden[i] : original[i]);
    }
    if(!case_ok && matrix_ok) std::printf("    matrix bank=%u pair=%d calls=%u\n",bank,pair,probe.calls);
    matrix_ok &= case_ok;
  }
  check_true("all 89 full banks: exact reversible 63-byte exchange, registers/X/context preserved", matrix_ok);

  core_61::enable();
  core_61::clear_extended_program_banks();
  for(usize i = 0; i < 63; ++i) set_ms_program_byte(i, (u8) (i + 1));
  const u8 empty[] = {0x1F, 0x56, 0x1F, 0x50}; // binary 31, not BCD 31
  run_program(empty, sizeof(empty));
  bool empty_ok = !core_61::extended_program_error() && core_61::get_IP() == 4;
  for(usize i = 0; i < 112; ++i) {
    u8 value = 0;
    empty_ok &= core_61::read_absolute_program(31U * 112U + i, value) &&
        value == (i < 63 ? i + 1 : 0);
    if(i < 63) empty_ok &= get_ms_program_byte(i) == 0;
  }
  check_true("unallocated binary bank 1F is zero-filled; operand is not a prefix", empty_ok);

  bool bounds_ok = true;
  for(u8 bank : {u8(89), u8(90), u8(255)}) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    for(usize i = 0; i < 63; ++i) set_ms_program_byte(i, (u8) (i + 1));
    const u8 invalid[] = {0x1F, 0x56, bank, 0x50};
    run_program(invalid, sizeof(invalid));
    bounds_ok &= core_61::is_CALC() && core_61::extended_program_error();
    for(usize i = 0; i < 63; ++i) bounds_ok &= get_ms_program_byte(i) == i + 1;
  }
  check_true("partial/out-of-range banks rejected before modifying Ms", bounds_ok);

  core_61::enable();
  core_61::clear_extended_program_banks();
  for(u16 bank = 1; bank < 32; ++bank)
    check_true("fill bank pool", core_61::write_absolute_program(bank * 112U, 0xA5));
  set_ms_program_byte(0, 0x7B);
  const u8 full[] = {0x1F, 0x56, 32, 0x50};
  run_program(full, sizeof(full));
  u8 value = 1;
  check_true("full pool fails atomically",
      core_61::extended_program_error() && get_ms_program_byte(0) == 0x7B &&
      core_61::read_absolute_program(32U * 112U, value) && value == 0);

  // Both operand seams, including a destination overlapping the next fetch.
  bool seams_ok = true;
  for(u8 start : {u8(109), u8(110), u8(111)}) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    for(usize i = 0; i < 63; ++i) set_ms_program_byte(i, 0x50);
    for(u16 i = 0; i < 112; ++i) core_61::write_absolute_program(i, 0x50);
    core_61::write_absolute_program(start, 0x1F);
    core_61::write_absolute_program(start + 1U, 0x56);
    core_61::write_absolute_program(start + 2U, 1);
    core_61::set_IP(start);
    press_matrix({2, 9});
    for(int i = 0; i < 256 && core_61::is_RUN(); ++i) core_61::step();
    seams_ok &= core_61::is_CALC() && !core_61::extended_program_error() &&
        core_61::active_program_bank() == 1 && core_61::get_IP() % 112U == start + 4U - 112U;
  }
  check_true("prefix/operand bank seams fetch the exchanged continuation", seams_ok);
}

static void test_extended_prefixes(void) {
  std::printf("expanded far-address and display prefixes:\n");
  static const u8 prefixes[] = {0x1FU, 0x2FU};
  for(u8 prefix : prefixes) {
    core_61::set_expanded_program_mode(false);
    core_61::enable();
    const u8 classic[] = {prefix, 0x07, 0x50};
    run_program(classic, sizeof(classic));
    check_near("classic prefix remains ROM command", read_live_x(), 7.0, 1e-8);
    check_true("classic prefix does not select bank",
        core_61::active_program_bank() == 0 &&
        !core_61::extended_program_error());
  }
  static const u8 native_conditions[] = {0x57, 0x59, 0x5C, 0x5E};
  for(u8 opcode : native_conditions) {
    for(u8 index = 0; index < 3; ++index) {
      core_61::set_expanded_program_mode(false);
      core_61::enable();
      if(index == 2) {
        char minus_one[8] = {'1','0','0','0','0','0','0','0'};
        write_stack_register(stack::X, '-', minus_one, 0);
      } else {
        press_matrix(digit_key(index));
      }
      const u8 native_condition[] = {opcode, 0x04, 0x07, 0x50, 0x08, 0x50};
      run_program(native_condition, sizeof(native_condition));
      const bool native_branches = core_61::get_IP() == 6;
      check_true("native condition reference",
          core_61::is_CALC() &&
          (native_branches || core_61::get_IP() == 4));

      core_61::set_expanded_program_mode(true);
      core_61::enable();
      core_61::clear_extended_program_banks();
      if(index == 2) {
        char minus_one[8] = {'1','0','0','0','0','0','0','0'};
        write_stack_register(stack::X, '-', minus_one, 0);
      } else {
        press_matrix(digit_key(index));
      }
      check_true("write far condition target",
          core_61::write_absolute_program(250, 0x50));
      const u8 far_condition[] = {0x1F, opcode, 0x02, 0x50, 0x50};
      run_program(far_condition, sizeof(far_condition));
      check_true("far condition matches ROM",
          core_61::active_program_bank() == (native_branches ? 2U : 0U) &&
          !core_61::extended_program_error());
    }
  }
  static const struct { u8 opcode; u8 reg; } loop_commands[] = {
      {0x58, 2}, {0x5A, 3}, {0x5B, 1}, {0x5D, 0}};
  for(const auto& loop : loop_commands) {
    for(u8 value = 1; value <= 3; ++value) {
      core_61::set_expanded_program_mode(false);
      core_61::enable();
      store_direct(loop.reg, value);
      const u8 native_loop[] = {loop.opcode, 0x04, 0x07, 0x50, 0x08, 0x50};
      run_program(native_loop, sizeof(native_loop));
      const bool native_branches = core_61::get_IP() == 6;
      char native_counter[15] = {};
      MK61Emu_ReadRegister(loop.reg, native_counter, SYMBOLS);
      core_61::set_expanded_program_mode(true);
      core_61::enable();
      core_61::clear_extended_program_banks();
      store_direct(loop.reg, value);
      check_true("write far loop target",
          core_61::write_absolute_program(250, 0x50));
      const u8 far_loop[] = {0x1F, loop.opcode, 0x02, 0x50, 0x50};
      run_program(far_loop, sizeof(far_loop));
      char reg[15] = {};
      MK61Emu_ReadRegister(loop.reg, reg, SYMBOLS);
      check_true("far FL0..FL3 matches ROM branch",
          core_61::active_program_bank() == (native_branches ? 2U : 0U) &&
          !core_61::extended_program_error());
      check_true("far FL0..FL3 counter value",
          read_register_decimal(loop.reg) == (value == 1 ? 1 : value - 1) &&
          std::memcmp(reg, native_counter, sizeof(reg)) == 0);
    }
  }
  core_61::set_expanded_program_mode(true);
  core_61::enable();
  core_61::clear_extended_program_banks();
  store_direct(0, 0);
  const u8 zero_loop[] = {0x1F, 0x5D, 0x02, 0x50, 0x50};
  run_program(zero_loop, sizeof(zero_loop));
  check_true("far FL0 zero counter is rejected",
      core_61::is_CALC() && core_61::extended_program_error());
  core_61::set_expanded_program_mode(true);
  static const u8 prefix_operands[] = {0x1FU, 0x2FU};
  for(u8 operand : prefix_operands) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    const u8 target = operand == 0x1FU ? 25U : 35U;
    ProgramBoundaryProbe probe = {};
    check_true("operand boundary hook installed",
        core_61::set_mk61_program_boundary_hook(
            &program_boundary_probe, &probe));
    u8 branch_with_prefix_operand[37] = {};
    for(u8& code : branch_with_prefix_operand) code = 0x50;
    branch_with_prefix_operand[0] = 0x51;
    branch_with_prefix_operand[1] = operand;
    branch_with_prefix_operand[target] = 0x07;
    run_program(branch_with_prefix_operand, sizeof(branch_with_prefix_operand));
    check_true("1F/2F operand is not an opcode",
        probe.calls == 3 &&
        probe.addresses[0] == 0 && probe.opcodes[0] == 0x51 &&
        probe.addresses[1] == target && probe.opcodes[1] == 0x07 &&
        probe.addresses[2] == target + 1U && probe.opcodes[2] == 0x50 &&
        !core_61::extended_program_error());
    check_near("operand fall-through result", read_live_x(), 7.0, 1e-8);
    core_61::clear_mk61_program_boundary_hook();

    core_61::enable();
    core_61::clear_extended_program_banks();
    u8 call_with_prefix_operand[37] = {};
    for(u8& code : call_with_prefix_operand) code = 0x50;
    call_with_prefix_operand[0] = 0x53;
    call_with_prefix_operand[1] = operand;
    call_with_prefix_operand[2] = 0x07;
    call_with_prefix_operand[target] = 0x08;
    call_with_prefix_operand[target + 1U] = 0x52;
    probe = {};
    check_true("CALL operand hook installed",
        core_61::set_mk61_program_boundary_hook(
            &program_boundary_probe, &probe));
    run_program(call_with_prefix_operand, sizeof(call_with_prefix_operand));
    check_true("1F/2F CALL operand retains ROM address",
        probe.calls == 5 &&
        probe.addresses[0] == 0 && probe.opcodes[0] == 0x53 &&
        probe.addresses[1] == target && probe.opcodes[1] == 0x08 &&
        probe.addresses[2] == target + 1U && probe.opcodes[2] == 0x52 &&
        probe.addresses[3] == 2 && probe.opcodes[3] == 0x07 &&
        probe.addresses[4] == 3 && probe.opcodes[4] == 0x50 &&
        !core_61::extended_program_error());
    core_61::clear_mk61_program_boundary_hook();
  }
  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 jump[] = {0x1F, 0x51, 0x02, 0x50, 0x50};
  check_true("write far bank", core_61::write_absolute_program(250, 0x07) &&
      core_61::write_absolute_program(251, 0x50));
  run_program(jump, sizeof(jump));
  check_true("far jump reaches bank 2", core_61::active_program_bank() == 2);
  check_near("far jump result", read_live_x(), 7.0, 1e-8);
  check_true("far jump no error", !core_61::extended_program_error());

  core_61::enable();
  core_61::clear_extended_program_banks();
  u8 highest_opcode = 0;
  bool empty_banks_are_zero = true;
  for(u16 address = core_61::MAX_PROGRAM_STEP;
      address < core_61::EXTENDED_ADDRESS_LIMIT; ++address) {
    u8 value = 0xFF;
    if(!core_61::read_absolute_program(address, value) || value != 0)
      empty_banks_are_zero = false;
  }
  check_true("unallocated banks read as zeros without allocating slots",
      empty_banks_are_zero);
  check_true("highest absolute address is writable",
      core_61::write_absolute_program(9999, 0x07) &&
      core_61::write_absolute_program(9970, 0xFF) &&
      core_61::read_absolute_program(9999, highest_opcode) &&
      highest_opcode == 0x07);
  core_61::clear_extended_program_banks();
  check_true("clear releases distant bank storage",
      core_61::read_absolute_program(9999, highest_opcode) &&
      highest_opcode == 0x00 &&
      core_61::write_absolute_program(9999, 0x08));
  bool reused_bank_is_zero = true;
  for(u16 address = 9968; address < 9999; ++address) {
    u8 value = 0xFF;
    if(!core_61::read_absolute_program(address, value) || value != 0)
      reused_bank_is_zero = false;
  }
  check_true("reused bank storage keeps unwritten bytes zero", reused_bank_is_zero);
  check_true("partial bank write leaves both neighbours zero",
      core_61::write_absolute_program(250, 0x07) &&
      core_61::read_absolute_program(249, highest_opcode) && highest_opcode == 0 &&
      core_61::read_absolute_program(251, highest_opcode) && highest_opcode == 0);

  core_61::enable();
  core_61::clear_extended_program_banks();
  u8 populated_far_banks = 0;
  for(u16 bank = 1; bank <= 31; ++bank) {
    if(core_61::write_absolute_program(
           (u16) (bank * core_61::MAX_PROGRAM_STEP), 0x07) &&
        core_61::write_absolute_program(
           (u16) (bank * core_61::MAX_PROGRAM_STEP + 1), 0x50))
      populated_far_banks++;
  }
  check_true("32 bank slots include active bank",
      populated_far_banks == 31 &&
      !core_61::write_absolute_program(
          (u16) (32U * core_61::MAX_PROGRAM_STEP), 0x07));
  const u8 full_pool_jump[] = {0x1F, 0x51, 0x34, 0x72, 0x50};
  run_program(full_pool_jump, sizeof(full_pool_jump));
  check_true("full bank pool still runs populated bank",
      core_61::active_program_bank() == 31 &&
      !core_61::extended_program_error());
  check_near("full bank pool result", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  u8 edge_page[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  for(usize index = 0; index < core_61::MAX_PROGRAM_STEP; ++index)
    edge_page[index] = 0x50;
  edge_page[110] = 0x1F;
  edge_page[111] = 0x51;
  core_61::set_code_page(edge_page);
  check_true("write cross-bank prefix operands",
      core_61::write_absolute_program(112, 0x02) &&
      core_61::write_absolute_program(113, 0x50) &&
      core_61::write_absolute_program(250, 0x07) &&
      core_61::write_absolute_program(251, 0x50));
  core_61::set_IP(110);
  press_matrix({2, 9});
  for(int index = 0; index < 256 && core_61::is_RUN(); ++index)
    core_61::step();
  check_true("far prefix crosses 112-byte boundary",
      core_61::active_program_bank() == 2 &&
      !core_61::extended_program_error());
  check_near("cross-bank far result", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  check_true("write bank-local K2",
      core_61::write_absolute_program(224, 0x56) &&
      core_61::write_absolute_program(225, 0x01));
  set_ms_program_byte(0, 0x54);
  set_ms_program_byte(1, 0x50);
  const u8 bank_exchange[] = {0x1F, 0x51, 0x02, 0x24, 0x50};
  run_program(bank_exchange, sizeof(bank_exchange));
  u8 bank_code = 0;
  u8 root_code = 0;
  check_true("K2 exchanges current far bank",
      core_61::active_program_bank() == 2 &&
      core_61::read_absolute_program(224, bank_code) &&
      core_61::read_absolute_program(0, root_code) &&
      bank_code == 0x54 && root_code == 0x1F &&
      get_ms_program_byte(0) == 0x56);

  core_61::set_expanded_program_mode(true);
  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 call[] = {0x1F, 0x53, 0x01, 0x20, 0x50};
  check_true("write far subroutine", core_61::write_absolute_program(120, 0x07) &&
      core_61::write_absolute_program(121, 0x52));
  run_program(call, sizeof(call));
  check_true("far return reaches bank 0", core_61::active_program_bank() == 0);
  check_near("far call result", read_live_x(), 7.0, 1e-8);
  check_true("far call no error", !core_61::extended_program_error());

  core_61::enable();
  core_61::clear_extended_program_banks();
  check_true("write mixed near/far calls",
      core_61::write_absolute_program(112, 0x53) &&
      core_61::write_absolute_program(113, 0x10) &&
      core_61::write_absolute_program(114, 0x52) &&
      core_61::write_absolute_program(122, 0x07) &&
      core_61::write_absolute_program(123, 0x52));
  const u8 mixed_calls[] = {0x1F, 0x53, 0x01, 0x12, 0x50};
  run_program(mixed_calls, sizeof(mixed_calls));
  check_true("mixed near/far returns unwind",
      core_61::active_program_bank() == 0 &&
      !core_61::extended_program_error());
  check_near("mixed calls result", read_live_x(), 7.0, 1e-8);

  // Ten levels cross more banks than the original calculator's return stack
  // can hold; every ordinary RET must return after the entire 1F sequence.
  core_61::enable();
  core_61::clear_extended_program_banks();
  for(u16 bank = 1; bank <= 10; ++bank) {
    const u16 address = (u16) (bank * core_61::MAX_PROGRAM_STEP);
    if(bank == 10) {
      check_true("write deepest subroutine",
          core_61::write_absolute_program(address, 0x07) &&
          core_61::write_absolute_program((u16) (address + 1U), 0x52));
      continue;
    }
    const u16 target = (u16) ((bank + 1U) * core_61::MAX_PROGRAM_STEP);
    const u8 high = (u8) (((target / 1000U) << 4) | ((target / 100U) % 10U));
    const u8 low = (u8) ((((target / 10U) % 10U) << 4) | (target % 10U));
    check_true("write nested far subroutine",
        core_61::write_absolute_program(address, 0x1F) &&
        core_61::write_absolute_program((u16) (address + 1U), 0x53) &&
        core_61::write_absolute_program((u16) (address + 2U), high) &&
        core_61::write_absolute_program((u16) (address + 3U), low) &&
        core_61::write_absolute_program((u16) (address + 4U), 0x52));
  }
  const u8 deep_call[] = {0x1F, 0x53, 0x01, 0x12, 0x50};
  run_program(deep_call, sizeof(deep_call));
  check_true("nested far calls unwind to bank 0",
      core_61::active_program_bank() == 0 && !core_61::extended_program_error());
  check_near("nested far call result", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 conditional[] = {0x1F, 0x57, 0x02, 0x50, 0x50};
  check_true("write far conditional target",
      core_61::write_absolute_program(250, 0x50));
  set_x_bcd(0x00000001U);
  run_program(conditional, sizeof(conditional));
  check_true("far x!=0 continues", core_61::active_program_bank() == 0);

  core_61::enable();
  core_61::clear_extended_program_banks();
  set_x_bcd(0x00000000U);
  run_program(conditional, sizeof(conditional));
  check_true("far x!=0 takes operand on zero",
      core_61::active_program_bank() == 2);

  core_61::enable();
  core_61::clear_extended_program_banks();
  char address_mantissa[8] = {'2','5','0','0','0','0','0','0'};
  write_stack_register(stack::X, ' ', address_mantissa, 2);
  press_matrix({6, 9}); // X -> R
  press_matrix(digit_key(0));
  check_near("far indirect register input", read_live_x(), 250.0, 1e-8);
  check_true("write far indirect target",
      core_61::write_absolute_program(249, 0x07) &&
      core_61::write_absolute_program(250, 0x50));
  const u8 indirect[] = {0x1F, 0x80, 0x50};
  run_program(indirect, sizeof(indirect));
  check_true("far indirect reaches bank 2",
      core_61::active_program_bank() == 2 && !core_61::extended_program_error());
  check_near("far indirect result", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  set_x_bcd(0x00000007U);
  const u8 display[] = {0x2F, 0x01, 0x2F, 0x2A, 0x2F, 0x0E, 0x50};
  run_program(display, sizeof(display));
  const u8* frame = core_61::segment_display_frame();
  check_true("segment mode active", frame != nullptr);
  check_true("segment strobe stores X", frame != nullptr && frame[1] == 7);
  check_true("segment strobe advances", core_61::extended_display_cursor() == 2);
  check_near("segment strobe leaves X", read_live_x(), 7.0, 1e-8);
  check_true("segment command no error", !core_61::extended_program_error());

  core_61::enable();
  core_61::clear_extended_program_banks();
  const char mask_mantissa[8] = {'2','5','5','0','0','0','0','0'};
  write_stack_register(stack::X, ' ', mask_mantissa, 2);
  const u8 sign_segments[] = {0x2F, 0x2A, 0x2F, 0x0E, 0x50};
  run_program(sign_segments, sizeof(sign_segments));
  frame = core_61::segment_display_frame();
  check_true("sign position accepts all eight segment bits",
      frame != nullptr && frame[0] == 0xFF &&
      core_61::extended_display_cursor() == 1 &&
      !core_61::extended_program_error());
  check_near("sign mask leaves X", read_live_x(), 255.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  set_x_bcd(0x00000007U);
  run_program(display, sizeof(display));
  core_61::ContextBuffer display_snapshot = {};
  check_true("save segmented display context",
      core_61::save_context(display_snapshot));
  core_61::enable();
  check_true("restore segmented display context",
      core_61::restore_context(display_snapshot));
  frame = core_61::segment_display_frame();
  check_true("segment frame survives context lease",
      frame != nullptr && frame[1] == 7 &&
      core_61::extended_display_cursor() == 2);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 automatic[] = {0x2F, 0x01, 0x2F, 0x2A, 0x07, 0x50};
  run_program(automatic, sizeof(automatic));
  frame = core_61::segment_display_frame();
  check_true("segment auto follows X", frame != nullptr && frame[1] == 7);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 held[] = {0x2F, 0x01, 0x2F, 0x2A, 0x2F, 0x50, 0x07, 0x50};
  run_program(held, sizeof(held));
  frame = core_61::segment_display_frame();
  check_true("segment hold ignores later X", frame != nullptr && frame[1] == 0);
  check_near("hold leaves arithmetic X", read_live_x(), 7.0, 1e-8);
  const u32 held_revision = core_61::extended_display_revision();
  check_true("manual display recovery restores ordinary live X view",
      core_61::restore_standard_display() &&
      core_61::segment_display_frame() == nullptr &&
      core_61::extended_display_auto() &&
      !core_61::extended_display_segmented() &&
      core_61::extended_display_cursor() == 0 &&
      core_61::extended_display_revision() == held_revision + 1U);
  check_true("ordinary display recovery is idempotent",
      !core_61::restore_standard_display() &&
      core_61::extended_display_revision() == held_revision + 1U);
  check_near("manual display recovery leaves X", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 numeric_strobe[] = {0x2F, 0x50, 0x07, 0x2F, 0x0E, 0x50};
  run_program(numeric_strobe, sizeof(numeric_strobe));
  char indicator[INDICATOR_STRING_LENGTH] = {};
  (void) core_61::update_indicator(indicator, SYMBOLS);
  check_true("numeric hold strobe publishes X",
      !core_61::extended_display_auto() && std::strchr(indicator, '7') != nullptr);
  check_near("numeric strobe leaves X", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 clear_segments[] = {
      0x2F, 0x01, 0x2F, 0x2A, 0x07, 0x2F, 0x0D, 0x50};
  run_program(clear_segments, sizeof(clear_segments));
  frame = core_61::segment_display_frame();
  bool all_blank = frame != nullptr;
  for(u8 index = 0; frame != nullptr && index < 12; ++index)
    all_blank &= frame[index] == 0;
  check_true("segment clear stays blank",
      all_blank && !core_61::extended_display_auto());
  check_near("segment clear leaves X", read_live_x(), 7.0, 1e-8);

  core_61::enable();
  core_61::clear_extended_program_banks();
  const u8 clear_and_resume[] = {
      0x2F, 0x50, 0x2F, 0x0D, 0x2F, 0x52, 0x07, 0x50};
  run_program(clear_and_resume, sizeof(clear_and_resume));
  check_true("numeric display resumes", core_61::extended_display_auto());
  check_near("resume follows X", read_live_x(), 7.0, 1e-8);
}

static void test_extended_opcode_matrix(void) {
  std::printf("expanded 1F/2F opcode matrix:\n");
  core_61::set_expanded_program_mode(true);
  static const u8 indirect_families[] = {
      0x70, 0x80, 0x90, 0xA0, 0xC0, 0xE0};
  const char one[8] = {'1','0','0','0','0','0','0','0'};
  const char zero[8] = {'0','0','0','0','0','0','0','0'};
  for(u8 family : indirect_families) {
    const bool conditional = family == 0x70 || family == 0x90 ||
                             family == 0xC0 || family == 0xE0;
    for(u8 reg = 0; reg < 16; ++reg) {
      const u8 opcode = (u8) (family | reg);
      const u16 initial = reg <= 3 ? 251U : reg <= 6 ? 249U : 250U;
      for(u8 path = 0; path < (conditional ? 2U : 1U); ++path) {
        core_61::enable();
        core_61::clear_extended_program_banks();
        set_register_integer(reg, initial);
        // A conditional indirect opcode takes its register address only when
        // the native predicate is false. Exercise both paths for every Rn.
        const bool take_target = path == 0;
        const bool negative = family == 0x90 ? take_target :
                              family == 0xC0 ? !take_target : false;
        const bool x_is_zero = family == 0x70 ? take_target :
                               family == 0xE0 ? !take_target : false;
        write_stack_register(stack::X, negative ? '-' : ' ',
                             x_is_zero ? zero : one, 0);
        const bool wrote = core_61::write_absolute_program(250, 0x07) &&
            core_61::write_absolute_program(251,
                family == 0xA0 ? 0x52 : 0x50);
        const u8 program[] = {0x1F, opcode, 0x08, 0x50};
        if(wrote) run_program(program, sizeof(program));
        const bool returned = family == 0xA0 ||
                              (conditional && !take_target);
        const u16 expected_reg = take_target ? 250U : initial;
        const bool ok = wrote && core_61::is_CALC() &&
            !core_61::extended_program_error() &&
            core_61::active_program_bank() == (returned ? 0U : 2U) &&
            std::fabs(read_register_decimal(reg) - expected_reg) < 1e-7 &&
            std::fabs(read_live_x() - (returned ? 8.0 : 7.0)) < 1e-7;
        if(!ok) {
          std::printf("  FAIL 1F %02X %s: bank=%u X=%.8g R%X=%.8g error=%d\n",
              opcode, take_target ? "taken" : "fallthrough",
              core_61::active_program_bank(), read_live_x(), reg,
              read_register_decimal(reg), core_61::extended_program_error());
          g_failures++;
        }
      }
    }
  }
  std::printf("  checked all 96 indirect opcodes and 64 conditional fallthroughs\n");

  const char mask[8] = {'2','5','5','0','0','0','0','0'};
  for(u8 position = 0; position < 12; ++position) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    write_stack_register(stack::X, ' ', mask, 2);
    const u8 program[] = {0x2F, 0x50, 0x2F, position,
                          0x2F, 0x2A, 0x2F, 0x0E, 0x50};
    run_program(program, sizeof(program));
    const u8* frame = core_61::segment_display_frame();
    bool correct = frame != nullptr &&
        core_61::extended_display_cursor() == (position + 1U) % 12U &&
        !core_61::extended_program_error();
    for(u8 index = 0; frame != nullptr && index < 12; ++index)
      correct &= frame[index] == (index == position ? 0xFFU : 0U);
    char label[64] = {};
    std::snprintf(label, sizeof(label), "2F position %02X accepts mask FF", position);
    check_true(label, correct);
  }

  core_61::enable();
  core_61::clear_extended_program_banks();
  set_x_bcd(0x00000007U);
  const u8 rotate[] = {0x2F, 0x50, 0x2F, 0x2A, 0x2F, 0x25,
                       0x2F, 0x0E, 0x50};
  run_program(rotate, sizeof(rotate));
  const u8* frame = core_61::segment_display_frame();
  check_true("2F 25 rotates without drawing",
      frame != nullptr && frame[0] == 0 && frame[1] == 7 &&
      core_61::extended_display_cursor() == 2 &&
      !core_61::extended_program_error());

  core_61::enable();
  core_61::clear_extended_program_banks();
  set_x_bcd(0x00000007U);
  const u8 numeric_view[] = {0x2F, 0x50, 0x2F, 0x2A,
                             0x2F, 0x0E, 0x2F, 0x30, 0x50};
  run_program(numeric_view, sizeof(numeric_view));
  check_true("2F 30 restores numeric view",
      core_61::segment_display_frame() == nullptr &&
      !core_61::extended_display_segmented() &&
      !core_61::extended_program_error());

  const u8 unsupported_prefixes[] = {0x1F, 0x2F};
  for(const u8 bad_prefix : unsupported_prefixes) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    const u8 invalid[] = {bad_prefix,
        (u8) (bad_prefix == 0x1F ? 0x2F : 0x0C), 0x50};
    run_program(invalid, sizeof(invalid));
    check_true("unsupported prefix subcode stops with error",
        core_61::is_CALC() && core_61::extended_program_error());
  }
}

static void test_packed_segment_frames(void) {
  std::printf("packed segment frames and register formatting:\n");
  core_61::set_expanded_program_mode(true);
  const u8 publish[] = {0x2F,0x50,0x2F,0x2A,0x2F,0x53,0x50};
  const u8 publish_again[] = {0x2F,0x53,0x50};
  const u8 masks[12] = {0,255,128,1,2,4,8,16,32,64,57,55};
  core_61::enable();
  core_61::clear_extended_program_banks();
  for(u8 r=0;r<4;++r)
    set_register_integer(r, masks[r*3] | (u32(masks[r*3+1])<<8) |
                             (u32(masks[r*3+2])<<16));
  set_x_bcd(0x00000007U);
  run_program(publish,sizeof(publish));
  check_true("packed publish includes dots and sign positions",
      !core_61::extended_program_error() &&
      std::memcmp(core_61::segment_display_frame(),masks,12)==0);
  const u32 revision=core_61::extended_display_revision();
  run_program(publish_again,sizeof(publish_again));
  check_true("identical frame does not redraw",
      revision==core_61::extended_display_revision());
  check_near("packed publish preserves X",read_live_x(),7,0);
  set_register_integer(3,0x1000000U);
  run_program(publish_again,sizeof(publish_again));
  check_true("invalid last word leaves entire frame intact",
      core_61::extended_program_error() &&
      revision==core_61::extended_display_revision() &&
      std::memcmp(core_61::segment_display_frame(),masks,12)==0);

  // Cover every source register, including aliases of the four destination
  // words, cursor wrapping, leading zeroes, and the full eight-digit range.
  const u8 decimal_masks[10]={63,6,91,79,102,109,125,7,127,111};
  const u32 values[3]={0,1234567,99999999};
  for(u8 r=0;r<16;++r) for(u32 value:values) {
    // Aliases must also be valid packed words before formatting.
    if(r<4 && value>=0x1000000U) continue;
    core_61::enable();
    core_61::clear_extended_program_banks();
    for(u8 w=0;w<4;++w)set_register_integer(w,0);
    set_register_integer(r,value);
    u8 expected[12]={};
    if(r<4) for(u8 b=0;b<3;++b)expected[r*3+b]=u8(value>>(8*b));
    u32 digits=value;
    for(int i=7;i>=0;--i) {expected[(10+i)%12]=decimal_masks[digits%10];digits/=10;}
    set_x_bcd(0x00000007U);
    const u8 format[]={0x2F,0x50,0x2F,0x2A,0x2F,0x0A,0x2F,u8(0x60+r),0x50};
    run_program(format,sizeof(format));
    const u8 blank[12]={};
    check_true("decimal formatting stays off-screen",
        !core_61::extended_program_error() &&
        std::memcmp(core_61::segment_display_frame(),blank,12)==0 &&
        core_61::extended_display_cursor()==6);
    run_program(publish_again,sizeof(publish_again));
    check_true("decimal register frame matches independent digits",
        std::memcmp(core_61::segment_display_frame(),expected,12)==0);
    check_near("decimal formatting preserves X",read_live_x(),7,0);
  }

  // A nonstandard alphabet with dots, spanning a program-bank boundary.
  const u8 alphabet[16]={0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,
                         0xF8,0xF9,0xFA,0xFB,0xFC,0xFD,0xFE,0xFF};
  const u32 hex_values[]={0U,0x012345U,0x6789ABU,0xCDEF01U,0xFFFFFFU};
  for(u32 value:hex_values) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    for(u8 w=0;w<4;++w)set_register_integer(w,0);
    for(u8 i=0;i<16;++i)core_61::write_absolute_program(218+i,alphabet[i]);
    set_register_integer(0xC,value);set_register_integer(0xF,218);
    const u8 format[]={0x2F,0x50,0x2F,0x2A,0x2F,0x7C,0x2F,0x53,0x50};
    run_program(format,sizeof(format));
    u8 expected[12]={};
    for(int i=5;i>=0;--i) {expected[i]=alphabet[value%16];value/=16;}
    check_true("hex frame uses supplied alphabet across banks",
        !core_61::extended_program_error() &&
        std::memcmp(core_61::segment_display_frame(),expected,12)==0 &&
        core_61::extended_display_cursor()==6);
  }

  // Reject overflow, fractions, signs, malformed BCD and an overrun table
  // before changing any packed word, cursor, or visible frame.
  for(u8 bad=0;bad<7;++bad) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    for(u8 w=0;w<4;++w)set_register_integer(w,0xFFFFFFU);
    set_register_integer(0xC,bad==0 ? 0x1000000U : 1);
    set_register_integer(0xF,bad==1 ? 9985 : 112);
    const usize base=0xCU*MK61_MEMORY_PAGE_TETRADES;
    if(bad==2)ringM[base+24]=9; // negative
    if(bad==3) {ringM[base+27]=1;ringM[base+33]=9;} // 0.1
    if(bad==4)ringM[base+21]=0xA; // nonnumeric digit
    if(bad==5) {ringM[base+27]=8;} // decimal 100000000
    if(bad==6)set_register_integer(3,0x1000000U);
    const u8 invalid[]={0x2F,0x50,0x2F,0x2A,0x2F,u8(bad==5?0x6C:0x7C),0x50};
    run_program(invalid,sizeof(invalid));
    check_true("invalid format fails without a partial write",
        core_61::extended_program_error() &&
        read_register_decimal(0)==0xFFFFFFU &&
        read_register_decimal(1)==0xFFFFFFU &&
        read_register_decimal(2)==0xFFFFFFU &&
        core_61::extended_display_cursor()==0);
  }
}

static void test_segment_sprite_load(void) {
  std::printf("indexed segment sprite loads:\n");
  const u8 load[] = {0x2F,0x50,0x2F,0x2A,0x2F,0x05,0x2F,0x8C,0x50};
  const u8 publish[] = {0x2F,0x53,0x50};
  for(u8 reg = 0; reg < 16; ++reg) {
    core_61::enable(); core_61::clear_extended_program_banks();
    for(u8 w=0; w<4; ++w) set_register_integer(w,0x1000000U);
    const u16 base = reg == 15 ? 256 : 206;
    const u16 index = reg == 15 ? base : 1;
    set_register_integer(15,base); set_register_integer(reg,index);
    u8 expected[12];
    for(u8 i=0;i<12;++i) {
      expected[i]=(u8)(i*23+reg*17);
      core_61::write_absolute_program(base+12*index+i,expected[i]);
    }
    set_x_bcd(0x00000007U);
    u8 program[sizeof(load)]; std::memcpy(program,load,sizeof(load));
    program[7]=0x80+reg;
    run_program(program,sizeof(program));
    const u8 blank[12]={};
    check_true("sprite load validates aliases and stays off-screen",
        !core_61::extended_program_error() &&
        std::memcmp(core_61::segment_display_frame(),blank,12)==0 &&
        core_61::extended_display_cursor()==5);
    check_near("sprite load preserves X",read_live_x(),7,0);
    run_program(publish,sizeof(publish));
    check_true("sprite load matches all twelve program mask bytes",
        std::memcmp(core_61::segment_display_frame(),expected,12)==0);
  }
  for(unsigned first=0; first<256; first+=12) {
    core_61::enable(); core_61::clear_extended_program_banks();
    set_register_integer(15,9988);set_register_integer(12,0);
    u8 expected[12];
    for(u8 i=0;i<12;++i) {
      expected[i]=(u8)(first+i);
      core_61::write_absolute_program(9988+i,expected[i]);
    }
    run_program(load,sizeof(load));run_program(publish,sizeof(publish));
    check_true("sprite load covers all mask values and last valid record",
        !core_61::extended_program_error() &&
        std::memcmp(core_61::segment_display_frame(),expected,12)==0);
  }
  for(unsigned bad=0;bad<8;++bad) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 w=0;w<4;++w)set_register_integer(w,0x123456);
    set_register_integer(15,bad==0?9989:112);
    set_register_integer(12,bad==1?9999:1);
    const usize operand=(bad>=5?15:12)*MK61_MEMORY_PAGE_TETRADES;
    if(bad==2 || bad==5) ringM[operand+24]=9;
    if(bad==3 || bad==6) {ringM[operand+27]=1;ringM[operand+33]=9;}
    if(bad==4 || bad==7) ringM[operand+21]=0xA;
    run_program(load,sizeof(load));
    check_true("invalid sprite read leaves buffers and cursor unchanged",
        core_61::extended_program_error() &&
        read_register_decimal(0)==0x123456 && read_register_decimal(3)==0x123456 &&
        core_61::extended_display_cursor()==5);
  }
}

static void set_stack_integer(stack reg, u32 value) {
  char digits[16] = {};
  std::snprintf(digits, sizeof(digits), "%u", (unsigned)value);
  const unsigned length = std::strlen(digits);
  for(unsigned i=length; i<8; ++i) digits[i]='0';
  (void)write_stack_register(reg,' ',digits,(isize)length-1);
}

static void test_indicator_plot() {
  using namespace mk61_plot;
  core_61::set_expanded_program_mode(true);
  const Size original = core_61::plot_frame().size;
  auto start = [](Size size) {
    core_61::enable();
    core_61::clear_extended_program_banks();
    check_true("plot geometry", core_61::set_plot_size(size));
  };
  auto execute = [](std::initializer_list<u8> program) {
    run_program(program.begin(), program.size());
    for(unsigned i=0; i<12000 && core_61::is_RUN(); ++i) core_61::step();
    return !core_61::is_RUN() && !core_61::extended_program_error();
  };
  for(auto size : {CLASSIC, LCD1602}) {
    start(size);
    check_true("GW, GH report indicator samples",
        execute({0x2F,0x14,0x44,0x2F,0x15,0x50}) &&
        read_register_decimal(4)==size.width && read_live_x()==size.height &&
        !core_61::plot_frame().pixels);
    start(size);
    // Same 27 calculator steps as programs/examples/Parabola.m61. FL0
    // counts down but GARG traverses the actual screen from left to right.
    set_register_integer(15, 425);
    bool ok=execute({0x2F,0x11,2,0x0B,0x0E,2,0x0E,0,0x0E,4,0x2F,0x13,
                     0x2F,0x14,0x40,0x60,0x2F,0x16,0x0E,0x22,0x2F,0x17,
                     0x5D,0x15,0x2F,0x12,0x50});
    const Frame frame=core_61::plot_frame();
    ok &= frame.pixels && read_live_reg(Y)==2 && read_live_x()==4 &&
          read_register_decimal(0)==1 && read_register_decimal(15)==425;
    for(unsigned i=0; ok && i<size.width; ++i) {
      const double arg=-2.+4.*i/(size.width-1);
      unsigned row=(unsigned)std::round((1.-arg*arg/4.)*(size.height-1));
      for(unsigned y=0;y<size.height;++y)
        ok &= frame.pixel(i,y)==(y==row);
    }
    check_true("parabola covers every column and preserves X/Y and RF",ok);
    MK61Emu_SetKeyPress(3,1);
    check_true("next calculator key dismisses plot",!core_61::plot_frame().pixels);
  }
  start(CLASSIC);
  check_true("unsupported geometry rejected", !core_61::set_plot_size({80,1}) &&
      !core_61::set_plot_size({40,8}) && core_61::plot_frame().size==CLASSIC);
  check_true("GARG alone keeps the numeric indicator",
      execute({1,0x2F,0x16,0x50}) && read_live_x()==191 && !core_61::plot_frame().pixels);
  start(CLASSIC);
  check_true("stop publishes without GSHOW after square",
      execute({5,0x0E,0x22,0x2F,0x10,0x50}) && core_61::plot_frame().pixels &&
      core_61::plot_frame().pixel(5,25) && read_live_reg(Y)==5 && read_live_x()==25);
  core_61::ContextBuffer saved;
  check_true("changing the surface discards the old stride across restore",
      core_61::save_context(saved) && core_61::set_plot_size(LCD1602) &&
      core_61::restore_context(saved) && !core_61::plot_frame().pixels);
  start(CLASSIC);
  check_true("fractional Y and X rounded once",
      execute({2,0x0A,5,0x0E,7,0x0A,4,0x2F,0x10,0x50}) &&
      core_61::plot_frame().pixels && core_61::plot_frame().pixel(3,7));
  start(CLASSIC);
  check_true("polyline break on out-of-window point",
      execute({0x2F,0x11,0,0x0E,0,0x2F,0x10,0x0E,1,0x0B,0x2F,0x17,
               0x0E,1,0,0x0E,1,0,0x2F,0x17,0x50}) &&
      core_61::plot_frame().pixels && core_61::plot_frame().pixel(0,0) &&
      core_61::plot_frame().pixel(10,10) && !core_61::plot_frame().pixel(5,5));
  start(CLASSIC);
  check_true("GSHOW stays atomic on later error",
      !execute({1,0x0E,2,0x2F,0x10,0x2F,0x12,0x2F,0x11,0x2F,0x0C,0x50}) &&
      core_61::plot_frame().pixels && core_61::plot_frame().pixel(1,2));
  check_true("standard display restores numeric view",
      core_61::restore_standard_display() && !core_61::plot_frame().pixels);
  start(CLASSIC);
  check_true("invalid window fails",!execute({0,0x0E,0,0x0E,0,0x0E,1,0x2F,0x13,0x50}));
  start(CLASSIC);
  check_true("zero counter fails",!execute({0,0x2F,0x16,0x50}));
  start(CLASSIC);
  check_true("oversized counter fails",!execute({1,9,3,0x2F,0x16,0x50}));
  start(CLASSIC);
  check_true("nonintegral counter fails",!execute({1,0x0A,5,0x2F,0x16,0x50}));
  start(CLASSIC);
  u8 page[112]={0x1F,0x51,0x01,0x11};
  page[111]=0x2F;
  core_61::write_absolute_program(112,0x10);
  core_61::write_absolute_program(113,0x50);
  set_stack_integer(Y,191); set_stack_integer(X,31);
  check_true("plot across bank seam and context restore",
      run_program(page,sizeof(page),true) && core_61::plot_frame().pixels &&
      core_61::plot_frame().pixel(191,31));
  start(original);
}

static void test_program_data_and_segment_points(void) {
  std::printf("program data tables, immediate registers and segment points:\n");
  bool reads_ok=true, immediates_ok=true, points_ok=true, invalid_ok=true;
  core_61::set_expanded_program_mode(true);
  for(u8 reg=0; reg<16; ++reg) for(u8 width : {u8(1),u8(3)}) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<16;++r)set_register_integer(r,100+r);
    const u16 base=211, index=reg==15?211:4;
    set_register_integer(15,base);set_register_integer(reg,index);
    const u32 expected=width==1?255:0xFEDCBA;
    for(u8 byte=0;byte<width;++byte)
      core_61::write_absolute_program(base+width*index+byte,(u8)(expected>>(8*byte)));
    double before[16];
    for(u8 r=0;r<16;++r)before[r]=read_register_decimal(r);
    for(u8 r=0;r<5;++r)set_stack_integer((stack)r,200+r);
    const u8 program[]={0x1F,u8((width==1?0xB0:0xD0)+reg),0x50};
    run_program(program,sizeof(program));
    bool case_ok = !core_61::extended_program_error() && read_live_x()==expected;
    for(u8 r=0;r<16;++r)case_ok &= read_register_decimal(r)==before[r];
    for(u8 r=0;r<5;++r)if((stack)r!=stack::X)case_ok &= read_live_reg((stack)r)==200+r;
    if(!case_ok && reads_ok)std::printf("lookup reg=%u width=%u X=%.8g expected=%u stack=%.8g/%.8g/%.8g/%.8g/%.8g\n",reg,width,read_live_x(),expected,read_live_reg((stack)0),read_live_reg((stack)1),read_live_reg((stack)2),read_live_reg((stack)3),read_live_reg((stack)4));
    reads_ok &= case_ok;
  }
  for(u8 width : {u8(1),u8(3)}) for(unsigned value=0;value<256;++value) {
    core_61::enable();core_61::clear_extended_program_banks();
    set_register_integer(15,10000-width);set_register_integer(7,0);
    const u32 expected=width==1?value:((value<<16)|0xFFFFU);
    for(u8 byte=0;byte<width;++byte)
      core_61::write_absolute_program(10000-width+byte,(u8)(expected>>(8*byte)));
    const u8 program[]={0x1F,u8(width==1?0xB7:0xD7),0x50};
    run_program(program,sizeof(program));
    reads_ok &= !core_61::extended_program_error() && read_live_x()==expected;
  }
  for(u8 reg=0;reg<16;++reg) for(u16 value : {u16(0),u16(9999)}) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<16;++r)set_register_integer(r,17);
    set_stack_integer(stack::X,42);
    const u8 program[]={0x1F,u8(0x40+reg),u8(value?0x99:0),u8(value?0x99:0),0x50};
    run_program(program,sizeof(program));
    immediates_ok &= !core_61::extended_program_error() && read_live_x()==42;
    for(u8 r=0;r<16;++r)immediates_ok &= read_register_decimal(r)==(r==reg?value:17);
  }
  // The lookup result must survive ordinary stores and arithmetic; the new
  // immediate must win over a preceding ROM write to the same register.
  core_61::enable();core_61::clear_extended_program_banks();
  core_61::write_absolute_program(211,35);
  const u8 mixed[]={7,0x47,0x1F,0x47,0x00,0x00,0x1F,0x4F,0x02,0x11,
                    0x1F,0xB7,0x4E,0x0E,1,0x10,0x50};
  run_program(mixed,sizeof(mixed));
  if(read_register_decimal(14)!=35 || read_live_x()!=36)std::printf("mixed lookup RE=%.8g X=%.8g error=%d\n",read_register_decimal(14),read_live_x(),core_61::extended_program_error());
  reads_ok &= !core_61::extended_program_error() && read_register_decimal(14)==35 && read_live_x()==36;
  check_true("byte/24-bit lookups: every register, aliases, seams, all byte values, last address, stack and arithmetic", reads_ok);
  check_true("immediate register constants: all registers, zero/9999, preserved X and ROM writeback", immediates_ok);

  const u8 publish[]={0x2F,0x53,0x50};
  for(unsigned mask=0;mask<256;++mask) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<4;++r)set_register_integer(r,0x080808);
    const u8 column=mask%12;
    set_stack_integer(stack::X,column*256U+mask);
    const u8 point[]={0x2F,0x50,0x2F,0x2A,0x2F,0x05,0x2F,0x54,0x50};
    run_program(point,sizeof(point));
    const u8 blank[12]={};
    const bool point_ok = !core_61::extended_program_error() && core_61::extended_display_cursor()==5 &&
        std::memcmp(core_61::segment_display_frame(),blank,12)==0 && read_live_x()==column*256U+mask;
    if(!point_ok && points_ok)std::printf("point mask=%u col=%u X=%.8g error=%d cursor=%u\n",mask,column,read_live_x(),core_61::extended_program_error(),core_61::extended_display_cursor());
    points_ok &= point_ok;
    run_program(publish,sizeof(publish));
    for(u8 i=0;i<12;++i) {
      const bool same=core_61::segment_display_frame()[i]==(i==column?mask:8);
      if(!same && points_ok)std::printf("point published mask=%u col=%u cell=%u actual=%u X=%.8g\n",mask,column,i,core_61::segment_display_frame()[i],read_live_x());
      points_ok &= same;
    }
    const u8 erase[]={0x2F,0x55,0x50};
    run_program(erase,sizeof(erase));run_program(publish,sizeof(publish));
    for(u8 i=0;i<12;++i) {
      const bool same=core_61::segment_display_frame()[i]==(i==column?0:8);
      if(!same && points_ok)std::printf("point erased mask=%u col=%u cell=%u actual=%u X=%.8g error=%d\n",mask,column,i,core_61::segment_display_frame()[i],read_live_x(),core_61::extended_program_error());
      points_ok &= same;
    }
  }
  core_61::enable();core_61::clear_extended_program_banks();
  for(u8 r=0;r<4;++r)set_register_integer(r,0x080808);
  // 2*256+255 is computed by the ROM immediately before the point strobe.
  const u8 computed[]={2,0x0E,2,5,6,0x12,0x0E,2,5,5,0x10,0x2F,0x54,0x50};
  run_program(computed,sizeof(computed));
  points_ok &= !core_61::extended_program_error() && std::fabs(read_register_decimal(0)-0xFF0808)<0.1;
  for(u8 opcode : {u8(0x54),u8(0x55)}) {
    set_stack_integer(stack::X,65535);
    const u8 transparent[]={0x2F,opcode,0x50};
    run_program(transparent,sizeof(transparent));
    points_ok &= !core_61::extended_program_error() && std::fabs(read_register_decimal(0)-0xFF0808)<0.1;
  }
  check_true("staged points: every mask, all columns, erase, transparent point, cursor and final ROM writeback",points_ok);

  for(u8 opcode : {u8(0xB7),u8(0xD7)}) for(unsigned bad=0;bad<5;++bad) {
    core_61::enable();core_61::clear_extended_program_banks();
    set_register_integer(15,bad==0?9999:112);set_register_integer(7,bad==0?1:0);
    const usize reg=(bad==4?15:7)*MK61_MEMORY_PAGE_TETRADES;
    if(bad==1)ringM[reg+24]=9;
    if(bad==2){set_register_integer(7,1);ringM[reg+27]=1;ringM[reg+33]=9;}
    if(bad==3 || bad==4)ringM[reg+21]=0xA;
    set_stack_integer(stack::X,42);
    const u8 program[]={0x1F,opcode,0x50};
    run_program(program,sizeof(program));
    invalid_ok &= core_61::extended_program_error() && read_live_x()==42;
  }
  for(u8 opcode : {u8(0x54),u8(0x55)}) for(unsigned bad=0;bad<5;++bad) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<4;++r)set_register_integer(r,0x080808);
    set_stack_integer(stack::X,bad==0?3072:bad==1?65536:1);
    if(bad==2)(void)write_stack_register(stack::X,'-',"10000000",0);
    if(bad==3)(void)write_stack_register(stack::X,' ',"10000000",-1);
    if(bad==4)set_register_integer(3,0x1000000);
    const u8 program[]={0x2F,opcode,0x50};
    run_program(program,sizeof(program));
    invalid_ok &= core_61::extended_program_error() && read_register_decimal(0)==0x080808;
  }
  core_61::enable();core_61::clear_extended_program_banks();set_register_integer(7,42);
  const u8 malformed[]={0x1F,0x47,0xA0,0,0x50};run_program(malformed,sizeof(malformed));
  invalid_ok &= core_61::extended_program_error() && read_register_decimal(7)==42;
  for(u8 opcode : {u8(0xB7),u8(0xD7),u8(0x54),u8(0x55),u8(0x47)}) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(unsigned bank=2;bank<34;++bank)core_61::write_absolute_program(bank*112,0xAB);
    for(u8 r=0;r<4;++r)set_register_integer(r,0x080808);
    set_register_integer(7,opcode==0x47?42:0);set_register_integer(15,448);
    set_stack_integer(stack::X,42);
    u8 page[112];std::memset(page,0x50,sizeof(page));
    const unsigned offset=opcode==0x47?108:110;
    page[0]=0x1F;page[1]=0x51;page[2]=0x01;page[3]=opcode==0x47?0x08:0x10;
    page[offset]=opcode==0x54 || opcode==0x55?0x2F:0x1F;page[offset+1]=opcode;
    if(opcode==0x47){page[offset+2]=0;page[offset+3]=7;}
    run_program(page,sizeof(page));
    invalid_ok &= core_61::extended_program_error() && read_live_x()==42 &&
        read_register_decimal(0)==0x080808 && read_register_decimal(7)==(opcode==0x47?42:0);
  }
  check_true("invalid data/points/immediates fail before modifying X or any buffer word", invalid_ok);
}

static void test_segment_layer_lists(void) {
  std::printf("atomic indexed segment layers:\n");
  const u16 list_address=221;
  const auto write_bytes=[](u16 address,const std::vector<u8>& bytes) {
    for(unsigned i=0;i<bytes.size();++i)core_61::write_absolute_program(address+i,bytes[i]);
  };
  const auto descriptor=[](u8 mode,u8 index,u16 base,u8 row=255,u8 divisor=0,u8 stride=0) {
    return std::vector<u8>{mode,index,row,divisor,stride,u8(base),u8(base>>8)};
  };
  const auto append=[](std::vector<u8>& list,const std::vector<u8>& d) {
    list.insert(list.end(),d.begin(),d.end());
  };
  const u8 compose[]={0x2F,0x50,0x2F,0x2A,0x2F,0x05,0x2F,0x56,0x50};
  const u8 publish[]={0x2F,0x53,0x50};
  bool aliases=true, order=true, invalid=true;
  core_61::set_expanded_program_mode(true);
  for(u8 reg=0;reg<16;++reg) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<16;++r)set_register_integer(r,r<4?0x1000000:100+r);
    set_register_integer(15,list_address);set_register_integer(reg,reg==15?list_address:0);
    const unsigned address=1005+12*(reg==15?list_address:0);
    std::vector<u8> expected(12);
    for(unsigned i=0;i<12;++i)expected[i]=u8(i*23+reg);
    write_bytes(address,expected);
    std::vector<u8> list{1};append(list,descriptor(0,reg,1005));write_bytes(list_address,list);
    double saved[16];for(u8 r=0;r<16;++r)saved[r]=read_register_decimal(r);
    for(u8 r=0;r<5;++r)set_stack_integer((stack)r,200+r);
    run_program(compose,sizeof(compose));
    aliases &= !core_61::extended_program_error() && core_61::extended_display_cursor()==5;
    for(u8 r=0;r<5;++r)aliases &= read_live_reg((stack)r)==200+r;
    for(u8 r=4;r<16;++r)aliases &= read_register_decimal(r)==saved[r];
    const u8 blank[12]={};
    aliases &= std::memcmp(core_61::segment_display_frame(),blank,12)==0;
    run_program(publish,sizeof(publish));
    aliases &= std::memcmp(core_61::segment_display_frame(),expected.data(),12)==0;
  }
  check_true("layer lists preserve stack/cursor/registers, replace invalid buffers, cover every index alias and bank seams",aliases);

  core_61::enable();core_61::clear_extended_program_banks();
  set_register_integer(15,list_address);set_register_integer(0,0);set_register_integer(4,25);
  for(u8 r=5;r<10;++r)set_register_integer(r,r+2);
  write_bytes(600,std::vector<u8>(12,8));
  // row 25/12 = 2; the record is index + 37*row. Apply a sprite, erase
  // its cell, skip a transparent sprite, then draw in a different cell.
  for(unsigned index=7;index<=10;++index) {
    const u32 point=index==9?65535:index==10?5*256+0xCC:7*256+0xA5;
    write_bytes(700+3*(index+74),{u8(point),u8(point>>8),u8(point>>16)});
  }
  std::vector<u8> layers{5};append(layers,descriptor(0,0,600));
  append(layers,descriptor(1,5,700,4,12,37));append(layers,descriptor(2,6,700,4,12,37));
  append(layers,descriptor(1,7,700,4,12,37));append(layers,descriptor(1,8,700,4,12,37));
  // Registers R5..R8 contain 7..10, independently of frame-buffer aliases.
  write_bytes(list_address,layers);run_program(compose,sizeof(compose));run_program(publish,sizeof(publish));
  for(unsigned cell=0;cell<12;++cell)
    order &= core_61::segment_display_frame()[cell]==(cell==5?0xCC:cell==7?0:8);
  order &= !core_61::extended_program_error();
  check_true("two-dimensional layer addressing, replacement order, erasure and transparent points",order);

  for(unsigned bad=0;bad<17;++bad) {
    core_61::enable();core_61::clear_extended_program_banks();
    for(u8 r=0;r<4;++r)set_register_integer(r,0x080808);
    set_register_integer(7,0);set_register_integer(8,0);set_register_integer(9,1);
    set_register_integer(15,list_address);set_stack_integer(stack::X,42);
    write_bytes(600,std::vector<u8>(12,0x77));write_bytes(700,{0x55,5,0});
    std::vector<u8> list{2};append(list,descriptor(0,7,600));append(list,descriptor(1,8,700));
    if(bad==0)list[0]=0;
    if(bad==1)list[0]=17;
    if(bad==2)list[1]=1;
    if(bad==3)list[8]=3;
    if(bad==4)list[9]=16;
    if(bad==5)list[10]=16;
    if(bad==6){list[10]=9;list[11]=0;}
    if(bad==7)list[11]=1;
    if(bad==8)list[12]=1;
    if(bad==9){list[13]=0x0E;list[14]=0x27;} // 9998, overruns three bytes
    if(bad==10)write_bytes(700,{0,12,0});
    if(bad==11)write_bytes(700,{255,255,255});
    const usize base=8*MK61_MEMORY_PAGE_TETRADES;
    if(bad==12)ringM[base+24]=9;
    if(bad==13){set_register_integer(8,1);ringM[base+27]=1;ringM[base+33]=9;}
    if(bad==14)ringM[base+21]=0xA;
    if(bad==15){list[10]=9;list[11]=1;list[12]=255;set_register_integer(9,9999);}
    write_bytes(list_address,list);
    if(bad==16){set_register_integer(15,9998);write_bytes(9998,{1});}
    run_program(compose,sizeof(compose));
    invalid &= core_61::extended_program_error() && read_live_x()==42 &&
        read_register_decimal(0)==0x080808 && read_register_decimal(3)==0x080808;
  }
  check_true("invalid count/descriptor/register/address/late layer rejects the entire frame without partial edits",invalid);

  core_61::enable();core_61::clear_extended_program_banks();
  set_register_integer(15,list_address);set_register_integer(0,2);
  std::vector<u8> list{1};append(list,descriptor(0,0,600));write_bytes(list_address,list);
  write_bytes(600,std::vector<u8>(12,0x6B));write_bytes(624,std::vector<u8>(12,0x77));
  const u8 after_store[]={0x0D,0x40,0x2F,0x50,0x2F,0x2A,0x2F,0x56,0x2F,0x53,0x50};
  run_program(after_store,sizeof(after_store));
  bool writeback=!core_61::extended_program_error();
  for(unsigned cell=0;cell<12;++cell)writeback &= core_61::segment_display_frame()[cell]==0x6B;
  check_true("layer list sees the completed preceding ROM register store",writeback);
}

static double first_random(bool enhanced, u32 seed) {
  const MatrixKey key_k = {10, 9};
  const MatrixKey key_bx = {11, 8};
  core_61::configure_random_seed(enhanced, seed);
  core_61::enable();
  press_matrix(key_k);
  press_matrix(key_bx);
  return read_live_x();
}

static double next_random(void) {
  press_matrix({10, 9});
  press_matrix({11, 8});
  return read_live_x();
}

static void test_random_seed_hook(void) {
  std::printf("calculator random seed hook:\n");

  const double authentic_a = first_random(false, 1234567);
  const double authentic_b = first_random(false, 7654321);
  check_near("MK61 repeat", authentic_a, authentic_b, 0.0);

  const double enhanced_a = first_random(true, 1234567);
  const double enhanced_b = first_random(true, 7654321);
  check_true("seed changes RNG", std::fabs(enhanced_a - enhanced_b) > 1e-8);
  check_true("RNG in [0,1)", enhanced_a >= 0.0 && enhanced_a < 1.0 &&
                                  enhanced_b >= 0.0 && enhanced_b < 1.0);

  core_61::configure_random_seed(true, 2468135);
  core_61::enable();
  check_true("enhanced mode enabled", core_61::random_seed_enabled());
  press_matrix({4, 1}); // обычная клавиша 2 не должна раскрывать скрытый поток
  check_near("ordinary key unchanged", read_live_x(), 2.0, 1e-8);

  // Математический вызов CORE арендует и внутренне сбрасывает эмулятор. Его
  // снимок должен также сохранять позицию внешнего потока.
  core_61::configure_random_seed(true, 11223344);
  core_61::enable();
  const double before_math = next_random();
  (void) mk_math::sin(1.0);
  const double after_math = next_random();

  core_61::configure_random_seed(true, 11223344);
  core_61::enable();
  const double reference_first = next_random();
  const double reference_second = next_random();
  check_near("math keeps RNG first", before_math, reference_first, 0.0);
  check_near("math keeps RNG stream", after_math, reference_second, 0.0);

  // Штатное ПЗУ выдавало лишь 179 разных значений (префикс из 26 значений и
  // цикл из 153). Улучшенный режим не должен наследовать этот короткий повтор;
  // допускаем несколько коллизий дней рождения в 7-разрядном пространстве.
  core_61::configure_random_seed(true, 99887766);
  core_61::enable();
  static constexpr int SAMPLE_COUNT = 256;
  u32 values[SAMPLE_COUNT] = {};
  int unique = 0;
  for(int i = 0; i < SAMPLE_COUNT; i++) {
    const u32 value = (u32) std::llround(next_random() * 10000000.0);
    bool seen = false;
    for(int j = 0; j < unique; j++) seen |= values[j] == value;
    if(!seen) values[unique++] = value;
  }
  check_true("no native short cycle", unique > 240);

  // Встроенный распознаватель ГСЧ работает после внешних обратных вызовов BEFORE
  // и следует итоговому коду замены. Замена 3B на NOP не должна ни подставлять
  // значение, ни продвигать поток.
  static constexpr u32 REPLACEMENT_SEED = 3141592;
  core_61::configure_random_seed(true, REPLACEMENT_SEED);
  core_61::enable();
  set_x_bcd(0x00000007U);
  CommandHookProbe suppress_rng = {};
  suppress_rng.replace = true;
  suppress_rng.replacement = (u8) MK61_NOP;
  const core_61::Mk61CommandHookHandle suppress_rng_handle =
      core_61::register_mk61_command_hook(
          0x3B, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &suppress_rng);
  (void) next_random();
  check_near("3B->NOP keeps X", read_live_x(), 7.0, 1e-8);
  check_true("remove RNG suppression",
      core_61::unregister_mk61_command_hook(suppress_rng_handle));
  const double after_suppressed = next_random();
  const double unsuppressed_reference = first_random(true, REPLACEMENT_SEED);
  check_near("3B->NOP keeps RNG stream", after_suppressed, unsuppressed_reference, 0.0);

  // И наоборот, замена другой команды на 3B должна взвести ту же однократную
  // подстановку A7, которая используется штатной командой K RNG.
  static constexpr u32 REDIRECTED_SEED = 2718281;
  core_61::configure_random_seed(true, REDIRECTED_SEED);
  core_61::enable();
  CommandHookProbe redirect_to_rng = {};
  redirect_to_rng.replace = true;
  redirect_to_rng.replacement = 0x3B;
  const core_61::Mk61CommandHookHandle redirect_handle =
      core_61::register_mk61_command_hook(
          0xD7, core_61::Mk61CommandHookPhase::BEFORE_EXECUTE,
          &command_hook_probe, &redirect_to_rng);
  press_kip7();
  const double redirected_random = read_live_x();
  check_true("D7->3B produces RNG value",
      redirected_random >= 0.0 && redirected_random < 1.0);
  check_true("remove D7->3B redirect",
      core_61::unregister_mk61_command_hook(redirect_handle));
  const double redirected_reference = first_random(true, REDIRECTED_SEED);
  check_near("D7->3B uses enhanced seed", redirected_random, redirected_reference, 0.0);

  core_61::configure_random_seed(false, 1);
  check_true("enhanced mode disabled", !core_61::random_seed_enabled());
}

static void test_core_boundaries(void) {
  std::printf("core boundary regressions:\n");
  core_61::set_expanded_program_mode(false);
  core_61::enable();

  m_IK1302.comma = core_61::COMMA_RUN_POSITION;
  const char* run_indicator = MK61Emu_GetIndicatorStr(SYMBOLS);
  check_true("RUN indicator bounded", std::strlen(run_indicator) < INDICATOR_STRING_LENGTH);
  check_true("GetComma exported", MK61Emu_GetComma() == core_61::COMMA_RUN_POSITION);

  char update_buffer[INDICATOR_STRING_LENGTH + 2];
  std::memset(update_buffer, 0, sizeof(update_buffer));
  update_buffer[INDICATOR_STRING_LENGTH] = 'A';
  update_buffer[INDICATOR_STRING_LENGTH + 1] = 'B';
  core_61::update_indicator(update_buffer, SYMBOLS);
  check_true("update indicator bounded",
    update_buffer[INDICATOR_STRING_LENGTH] == 'A' &&
    update_buffer[INDICATOR_STRING_LENGTH + 1] == 'B');

  m_IK1302.comma = 10;
  check_true("left comma bounded", std::strlen(MK61Emu_GetIndicatorStr(SYMBOLS)) < INDICATOR_STRING_LENGTH);

  char valid_mantissa[8] = {'1','2','3','4','5','6','7','8'};
  char invalid_mantissa[8] = {'1','2','3','x','5','6','7','8'};
  u8 ring_before[SIZE_RING_M];
  std::memcpy(ring_before, ringM, sizeof(ringM));
  check_true("reject exponent +100", !write_stack_register(stack::X, ' ', valid_mantissa, 100));
  check_true("reject exponent -100", !write_stack_register(stack::X, ' ', valid_mantissa, -100));
  check_true("reject bad BCD digit", !write_stack_register(stack::X, ' ', invalid_mantissa, 0));
  check_true("rejection is atomic", std::memcmp(ring_before, ringM, sizeof(ringM)) == 0);

  char terminated[15];
  std::memset(terminated, 'X', sizeof(terminated));
  read_stack_register(stack::X, terminated, SYMBOLS);
  check_true("stack text terminated", terminated[14] == 0);

  for(int expanded = 0; expanded <= 1; expanded++) {
    core_61::set_expanded_program_mode(expanded != 0);
    core_61::enable();
    u8 input[core_61::CODE_PAGE_BUFFER_SIZE] = {};
    u8 output[core_61::CODE_PAGE_BUFFER_SIZE] = {};
    for(usize i = 0; i < core_61::program_steps(); i++) input[i] = (u8) ((i * 37u + 11u) & 0xFFu);
    core_61::set_code_page(input);
    core_61::get_code_page(output);
    check_true(expanded ? "expanded code page" : "classic code page",
      std::memcmp(input, output, core_61::program_steps()) == 0);
  }

  core_61::set_expanded_program_mode(true);
  core_61::enable();
  ringM[15 * 42 + 21] = 7;
  check_true("R_F seeded", MK61Emu_Read_R_mantissa(15) != 0);
  core_61::clear_memory_registers();
  check_true("R_F cleared", MK61Emu_Read_R_mantissa(15) == 0);
}

static void test_program_boundary_yield(void) {
  std::printf("program command boundary yield:\n");
  core_61::clear_mk61_program_boundary_hook();
  core_61::set_expanded_program_mode(false);
  core_61::enable();

  u8 page[core_61::CODE_PAGE_BUFFER_SIZE] = {};
  for(usize i = 0; i < core_61::program_steps(); i++) page[i] = 0x50;
  page[0] = 0x01;
  page[1] = 0x02;
  page[2] = 0x50;
  core_61::set_code_page(page);
  core_61::set_IP(0);

  ProgramBoundaryProbe probe = {};
  probe.target = 0;
  probe.yield = true;
  check_true("boundary hook installed",
      core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &probe));
  check_true("second boundary hook rejected",
      !core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &probe));

  press_matrix({2, 9}); // C/P
  for(int i = 0; i < 32 && probe.calls == 0; i++) core_61::step();
  check_true("yielded before address 0",
      probe.calls > 0 && probe.last_address == 0 &&
      probe.last_opcode == 0x01 && core_61::program_boundary_yielded());

  const int repeated_before = probe.calls;
  core_61::step();
  check_true("same boundary repeats until resumed",
      probe.calls == repeated_before + 1 && probe.last_address == 0 &&
      probe.last_opcode == 0x01 && core_61::program_boundary_yielded());

  probe.target = 1;
  const int next_before = probe.calls;
  core_61::step();
  check_true("resume reaches following command",
      probe.calls > next_before && probe.last_address == 1 &&
      probe.last_opcode == 0x02 && core_61::program_boundary_yielded());

  core_61::ContextBuffer saved = {};
  check_true("caller context saved", core_61::save_context(saved));
  const i32 saved_ip = core_61::get_IP();
  set_x_bcd(0x12345678U);
  core_61::set_IP(17);
  check_true("caller context restored", core_61::restore_context(saved));
  check_true("boundary IP restored", core_61::get_IP() == saved_ip);

  core_61::clear_mk61_program_boundary_hook();
  check_true("boundary yield flag cleared",
      !core_61::program_boundary_yielded());
  for(int i = 0; i < 64 && core_61::is_RUN(); i++) core_61::step();
  check_true("program finishes after hook removal", core_61::is_CALC());

  // Адрес ловушки указывает на байт кода. Операнд двухбайтового перехода
  // используется внутри и не должен появляться как отдельная граница команды.
  core_61::enable();
  for(usize i = 0; i < core_61::program_steps(); i++) page[i] = 0x50;
  page[0] = 0x51; // БП / JMP
  page[1] = 0x02; // операнд назначения
  page[2] = 0x50;
  core_61::set_code_page(page);
  core_61::set_IP(0);
  probe = {};
  probe.target = 0;
  probe.yield = true;
  check_true("two-byte boundary hook installed",
      core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &probe));
  press_matrix({2, 9});
  check_true("two-byte opcode boundary",
      probe.calls > 0 && probe.last_address == 0 &&
      probe.last_opcode == 0x51 && core_61::program_boundary_yielded());
  probe.target = 2;
  core_61::step();
  check_true("two-byte operand is not a boundary",
      probe.last_address == 2 && probe.last_opcode == 0x50 &&
      core_61::program_boundary_yielded());
  core_61::clear_mk61_program_boundary_hook();

  // CALL использует другой путь ПЗУ и действительно показывает последовательный
  // операнд по общему микроадресу предварительной выборки. Но результатом должны
  // быть только настоящие границы кодов: CALL 95, RET по 95, затем HLT по 2.
  core_61::enable();
  for(usize i = 0; i < core_61::program_steps(); i++) page[i] = 0x50;
  page[0] = 0x53; // ПП / CALL
  page[1] = 0x95; // операнд назначения в том виде, как он введён на калькуляторе
  page[2] = 0x50;
  page[95] = 0x52;
  core_61::set_code_page(page);
  core_61::set_IP(0);
  probe = {};
  check_true("CALL boundary hook installed",
      core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &probe));
  press_matrix({2, 9});
  for(int i = 0; i < 256 && core_61::is_RUN(); i++) core_61::step();
  check_true("CALL operand is not a boundary",
      probe.calls == 3 &&
      probe.addresses[0] == 0 && probe.opcodes[0] == 0x53 &&
      probe.addresses[1] == 95 && probe.opcodes[1] == 0x52 &&
      probe.addresses[2] == 2 && probe.opcodes[2] == 0x50);
  check_true("CALL program finishes", core_61::is_CALC());
  core_61::clear_mk61_program_boundary_hook();

  // Вложенные вызовы тоже дважды показывают оба операнда; подавление должно
  // следовать стеку возвратов калькулятора, а не помнить лишь последний CALL.
  core_61::enable();
  for(usize i = 0; i < core_61::program_steps(); i++) page[i] = 0x50;
  page[0] = 0x53;
  page[1] = 0x90;
  page[2] = 0x50;
  page[90] = 0x53;
  page[91] = 0x95;
  page[92] = 0x52;
  page[95] = 0x52;
  core_61::set_code_page(page);
  core_61::set_IP(0);
  probe = {};
  check_true("nested CALL boundary hook installed",
      core_61::set_mk61_program_boundary_hook(
          &program_boundary_probe, &probe));
  press_matrix({2, 9});
  for(int i = 0; i < 512 && core_61::is_RUN(); i++) core_61::step();
  check_true("nested CALL operands are not boundaries",
      probe.calls == 5 &&
      probe.addresses[0] == 0 && probe.opcodes[0] == 0x53 &&
      probe.addresses[1] == 90 && probe.opcodes[1] == 0x53 &&
      probe.addresses[2] == 95 && probe.opcodes[2] == 0x52 &&
      probe.addresses[3] == 92 && probe.opcodes[3] == 0x52 &&
      probe.addresses[4] == 2 && probe.opcodes[4] == 0x50);
  check_true("nested CALL program finishes", core_61::is_CALC());
  core_61::clear_mk61_program_boundary_hook();
}

static void test_save_restore(void) {
  std::printf("core context save/restore isolation:\n");
  core_61::enable();
  MK61Emu_SetAngleUnit(DEGREE);
  core_61::edit_program = true;

  // Заполняем весь стек различающимися значениями.
  char mX[8] = {'1','2','3','4','5','0','0','0'}; write_stack_register(stack::X, ' ', mX, 2); // 123.45
  char mY[8] = {'6','7','8','9','0','0','0','0'}; write_stack_register(stack::Y, '-', mY, 0); // -6.789
  char mZ[8] = {'1','1','1','1','1','1','1','1'}; write_stack_register(stack::Z, ' ', mZ, 1); // 11.111111
  char mT[8] = {'9','8','7','6','5','4','3','2'}; write_stack_register(stack::T, ' ', mT, -3); // 0.0098765...

  const double bX = read_live_reg(stack::X);
  const double bY = read_live_reg(stack::Y);
  const double bZ = read_live_reg(stack::Z);
  const double bT = read_live_reg(stack::T);
  // X2 — защёлка экрана/дисплея, хранящаяся отдельно от стека X.
  char x2_before[24]; std::strncpy(x2_before, MK61Emu_GetIndicatorStr(SYMBOLS), sizeof(x2_before) - 1);
  x2_before[sizeof(x2_before) - 1] = 0;

  // Арендуем ядро для обычной операции и ошибки области определения (корня из
  // отрицательного числа, который фиксирует ЕГГОГ внутри аренды); ни одна из них
  // не должна проникнуть в рабочее состояние.
  (void) mk_math::sin(1.0);
  (void) mk_math::sqrt(-4.0);

  char x2_after[24]; std::strncpy(x2_after, MK61Emu_GetIndicatorStr(SYMBOLS), sizeof(x2_after) - 1);
  x2_after[sizeof(x2_after) - 1] = 0;

  check_true("angle preserved (DEGREE)", MK61Emu_GetAngleUnit() == DEGREE);
  check_true("edit mode preserved", core_61::edit_program);
  check_near("X preserved", read_live_reg(stack::X), bX, 1e-6);
  check_near("Y preserved", read_live_reg(stack::Y), bY, 1e-6);
  check_near("Z preserved", read_live_reg(stack::Z), bZ, 1e-6);
  check_near("T preserved", read_live_reg(stack::T), bT, 1e-6);
  check_true("X2/display preserved", std::strcmp(x2_before, x2_after) == 0);
}

static void test_context_slot_arbitration(void) {
  std::printf("core context slot arbitration:\n");
  core_61::ContextBuffer* trap = core_61::acquire_context_buffer(
      core_61::ContextBufferOwner::M61_TRAP);
  check_true("trap acquires shared slot", trap != nullptr);
  check_true("owned slot is stable",
      core_61::owned_context_buffer(
          core_61::ContextBufferOwner::M61_TRAP) == trap);
  check_true("math cannot overwrite trap",
      core_61::acquire_context_buffer(
          core_61::ContextBufferOwner::MATH_CORE) == nullptr);
  check_true("benchmark cannot overwrite trap",
      core_61::acquire_context_buffer(
          core_61::ContextBufferOwner::BENCHMARK) == nullptr);
  check_true("busy math fails without stealing slot",
      std::isnan(mk_math::sin(1.0)) &&
      core_61::owned_context_buffer(
          core_61::ContextBufferOwner::M61_TRAP) == trap);
  check_true("wrong owner cannot release trap",
      !core_61::release_context_buffer(
          core_61::ContextBufferOwner::MATH_CORE));
  check_true("trap releases shared slot",
      core_61::release_context_buffer(
          core_61::ContextBufferOwner::M61_TRAP));
  check_true("released slot has no owner",
      core_61::owned_context_buffer(
          core_61::ContextBufferOwner::M61_TRAP) == nullptr);
  core_61::ContextBuffer* benchmark = core_61::acquire_context_buffer(
      core_61::ContextBufferOwner::BENCHMARK);
  check_true("benchmark reuses released slot", benchmark == trap);
  check_true("benchmark releases shared slot",
      core_61::release_context_buffer(
          core_61::ContextBufferOwner::BENCHMARK));
}

#if MK61_CORE_HOT_TABLES_IN_SRAM > 0
static void test_hot_table_cache_eviction(void) {
  constexpr bool count_events = MK61_ENABLE_INTERNAL_STATISTICS;
  std::printf("core hot-table cache eviction:\n");
  shared_memory::reset_statistics();
  core_61::reset_hot_table_cache_statistics();
  core_61::enable();

  core_61::HotTableCacheSnapshot cache =
      core_61::hot_table_cache_statistics();
  check_true("cache enabled and resident",
      cache.enabled && cache.level == MK61_CORE_HOT_TABLES_IN_SRAM &&
      cache.cached && cache.bytes <= shared_memory::WORKSPACE_SIZE);

  core_61::ContextBuffer start = {};
  core_61::ContextBuffer cached_result = {};
  core_61::ContextBuffer flash_result = {};
  check_true("cache test start saved", core_61::save_context(start));
  static constexpr int STEPS = 37;
  for(int step = 0; step < STEPS; step++) core_61::step();

  // Новый foreground-владелец должен синхронно переключить ядро на Flash,
  // а не получить BUSY и не оставить ни одного указателя в перезаписанной SRAM.
  shared_memory::Lease foreground(
      shared_memory::Arena::WORKSPACE,
      shared_memory::Owner::MARKDOWN_VIEWER,
      shared_memory::WORKSPACE_SIZE);
  check_true("foreground evicts core cache", foreground.ok());
  cache = core_61::hot_table_cache_statistics();
  check_true("cache reports eviction",
      !cache.cached && cache.evictions == (count_events ? 1U : 0U));
  check_true("cached result saved after rebase",
      core_61::save_context(cached_result));

  check_true("start restored on Flash", core_61::restore_context(start));
  for(int step = 0; step < STEPS; step++) core_61::step();
  check_true("flash result saved", core_61::save_context(flash_result));
  check_true("SRAM and Flash execution are bit-identical",
      std::memcmp(cached_result.bytes, flash_result.bytes,
                  sizeof(cached_result.bytes)) == 0);
  cache = core_61::hot_table_cache_statistics();
  check_true("busy interval counted as Flash steps",
      cache.flash_steps == (count_events ? STEPS : 0));

  foreground.reset();
  core_61::enable();
  cache = core_61::hot_table_cache_statistics();
  check_true("cache reloads after foreground release",
      cache.cached && (count_events ? cache.loads >= 2 : cache.loads == 0));
  const shared_memory::Snapshot workspace =
      shared_memory::snapshot(shared_memory::Arena::WORKSPACE);
  check_true("arena records one successful reclaim",
      workspace.reclaim_attempts == (count_events ? 1U : 0U) &&
      workspace.reclaims == (count_events ? 1U : 0U) &&
      workspace.reclaim_failures == 0);

  // Returning from a language to the calculator must not leave the core on
  // Flash forever. The complete inactive runtime is first stashed in BULK;
  // only then may the optional table cache replace its resident workspace.
  workspace_swap::discard();
  {
    language_workspace::Lease focal(
        language_workspace::Owner::FOCAL, 512);
    check_true("language evicts table cache", focal.ok() && focal.fresh());
    if(focal.ok()) {
      std::memset(focal.data(), 0, focal.size());
      ((u8*) focal.data())[0] = 0x61;
      ((u8*) focal.data())[511] = 0x5A;
    }
  }
  core_61::enable();
  cache = core_61::hot_table_cache_statistics();
  const workspace_swap::Statistics swap = workspace_swap::statistics();
  check_true("calculator stashes language and reloads cache",
      cache.cached && swap.valid &&
      swap.owner == shared_memory::Owner::FOCAL && swap.raw_size == 512);
  {
    language_workspace::Lease focal(
        language_workspace::Owner::FOCAL, 512);
    check_true("language restores after table-cache eviction",
        focal.ok() && !focal.fresh() &&
        ((const u8*) focal.data())[0] == 0x61 &&
        ((const u8*) focal.data())[511] == 0x5A);
  }
}
#endif

#if MK61_CORE_NATIVE_HOT_PATHS
static bool compare_native_steps(const char* label, bool expanded) {
  core_61::set_expanded_program_mode(expanded);
  core_61::set_native_hot_paths_enabled(false);
  core_61::enable();

  core_61::ContextBuffer start = {};
  core_61::ContextBuffer reference = {};
  core_61::ContextBuffer native = {};
  static const MatrixKey keys[] = {
    {4, 1},   // 2
    {11, 8},  // ENTER
    {5, 1},   // 3
    {2, 8},   // +
    {10, 9},  // K
    {11, 8}   // K-function continuation
  };

  for(usize iteration = 0; iteration < 160; iteration++) {
    const usize phase = iteration %
        (sizeof(keys) / sizeof(keys[0]) * 8U);
    if((phase & 7U) < 4U) {
      const MatrixKey key = keys[phase / 8U];
      MK61Emu_SetKeyPress(key.x, key.y);
    } else {
      MK61Emu_SetKeyPress(0, 0);
    }

    if(!core_61::save_context(start)) {
      std::printf("  FAIL %s: cannot save start at step %lu\n",
          label, (unsigned long) iteration);
      return false;
    }

    core_61::set_native_hot_paths_enabled(false);
    core_61::step();
    if(!core_61::save_context(reference)) {
      std::printf("  FAIL %s: cannot save reference at step %lu\n",
          label, (unsigned long) iteration);
      return false;
    }

    if(!core_61::restore_context(start)) {
      std::printf("  FAIL %s: cannot restore start at step %lu\n",
          label, (unsigned long) iteration);
      return false;
    }
    core_61::set_native_hot_paths_enabled(true);
    core_61::step();
    if(!core_61::save_context(native)) {
      std::printf("  FAIL %s: cannot save native state at step %lu\n",
          label, (unsigned long) iteration);
      return false;
    }

    if(std::memcmp(reference.bytes, native.bytes,
                   sizeof(reference.bytes)) != 0) {
      usize offset = 0;
      while(offset < sizeof(reference.bytes) &&
            reference.bytes[offset] == native.bytes[offset]) offset++;
      std::printf(
          "  FAIL %s: state differs at step %lu byte %lu (%02X != %02X)\n",
          label, (unsigned long) iteration, (unsigned long) offset,
          (unsigned) reference.bytes[offset], (unsigned) native.bytes[offset]);
      return false;
    }

    // Continue from the reference timeline so every comparison starts from a
    // state produced exclusively by the original bit-serial decoder.
    if(!core_61::restore_context(reference)) {
      std::printf("  FAIL %s: cannot continue reference at step %lu\n",
          label, (unsigned long) iteration);
      return false;
    }
  }
  return true;
}

static void test_native_hot_paths(void) {
  std::printf("native microprogram hot paths vs bit-serial reference:\n");
  core_61::reset_native_hot_path_counts();
  check_true("classic full-state differential",
      compare_native_steps("classic", false));
  check_true("expanded full-state differential",
      compare_native_steps("expanded", true));
  check_true("IK06 r1 body 00 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_ZERO_REGION1) > 0);
  check_true("IK06 r2 body 00 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_ZERO_REGION2) > 0);
  check_true("IK06 r3 body 06 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_ADD_S_REGION3) > 0);
  check_true("IK06 r3 body 07 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_ADVANCE_REGION3) > 0);
  check_true("IK06 r3 body 09 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_RESET_REGION3) > 0);
  check_true("IK06 r1 wait body 40 exercised",
      core_61::native_hot_path_count(
          core_61::NativeHotPath::IK1306_WAIT_REGION1) > 0);
  core_61::set_native_hot_paths_enabled(true);
}
#endif

#if MK61_CORE_PACKED_AMK
static bool compare_packed_amk_steps(const char* label, bool expanded) {
  core_61::set_expanded_program_mode(expanded);
  core_61::set_packed_amk_enabled(false);
  core_61::enable();

  core_61::ContextBuffer start = {};
  core_61::ContextBuffer reference = {};
  core_61::ContextBuffer packed = {};
  static const MatrixKey keys[] = {
    {4, 1}, {11, 8}, {5, 1}, {2, 8}, {10, 9}, {11, 8}
  };

  for(usize iteration = 0; iteration < 160; iteration++) {
    const usize phase = iteration %
        (sizeof(keys) / sizeof(keys[0]) * 8U);
    if((phase & 7U) < 4U) {
      const MatrixKey key = keys[phase / 8U];
      MK61Emu_SetKeyPress(key.x, key.y);
    } else {
      MK61Emu_SetKeyPress(0, 0);
    }

    if(!core_61::save_context(start)) return false;
    core_61::set_packed_amk_enabled(false);
    core_61::step();
    if(!core_61::save_context(reference) ||
       !core_61::restore_context(start)) return false;

    core_61::set_packed_amk_enabled(true);
    core_61::step();
    if(!core_61::save_context(packed)) return false;
    if(std::memcmp(reference.bytes, packed.bytes,
                   sizeof(reference.bytes)) != 0) {
      usize offset = 0;
      while(offset < sizeof(reference.bytes) &&
            reference.bytes[offset] == packed.bytes[offset]) offset++;
      std::printf(
          "  FAIL %s: packed AMK differs at step %lu byte %lu "
          "(%02X != %02X)\n",
          label, (unsigned long) iteration, (unsigned long) offset,
          (unsigned) reference.bytes[offset], (unsigned) packed.bytes[offset]);
      return false;
    }
    if(!core_61::restore_context(reference)) return false;
  }
  return true;
}

static void test_packed_amk(void) {
  std::printf("packed AMK selector vs scalar full state:\n");
  check_true("classic packed-AMK differential",
      compare_packed_amk_steps("classic", false));
  check_true("expanded packed-AMK differential",
      compare_packed_amk_steps("expanded", true));
  core_61::set_packed_amk_enabled(true);
}
#endif

#if defined(MK61_CORE_EXTERNAL_BANKS) && MK61_CORE_EXTERNAL_BANKS
static u8 bank_external_memory[8192];
static bool bank_external_ready() { return true; }
static bool bank_external_read(u32 at, void* out, usize size) {
  if(at > sizeof(bank_external_memory) || size > sizeof(bank_external_memory) - at) return false;
  memcpy(out, bank_external_memory + at, size); return true;
}
static bool bank_external_write(u32 at, const void* in, usize size) {
  if(at > sizeof(bank_external_memory) || size > sizeof(bank_external_memory) - at) return false;
  memcpy(bank_external_memory + at, in, size); return true;
}
#endif
int main(void) {
#if defined(MK61_CORE_EXTERNAL_BANKS) && MK61_CORE_EXTERNAL_BANKS
  if(!shared_memory::configure_buffer_backend({sizeof(bank_external_memory),
      bank_external_ready, bank_external_read, bank_external_write, bank_external_ready})) return 1;
#endif
#if MK61_CORE_HOT_TABLES_IN_SRAM > 0
  test_hot_table_cache_eviction();
#endif
#if MK61_CORE_BODY_PROFILE
  core_61::reset_body_profile();
#endif
  test_pure_helpers();
  test_transcendental();
  test_authentic_core_smoke();
  test_extended_prefixes();
  test_virtual_return_x2();
  test_virtual_call_rom_addressing();
  test_far_condition_writeback();
  test_far_loop_x2();
  test_display_strobe_writeback();
  test_indicator_plot();
  test_extended_opcode_matrix();
  test_packed_segment_frames();
  test_segment_sprite_load();
  test_program_data_and_segment_points();
  test_segment_layer_lists();
  test_rom_command_hooks();
  test_mk61_command_lengths();
  test_mk61_command_hooks();
  test_ms_exchange_commands();
  test_far_ms_exchange();
  test_random_seed_hook();
  test_program_boundary_yield();
  test_core_boundaries();
  test_context_slot_arbitration();
  test_save_restore();

#if MK61_CORE_BODY_PROFILE
  dump_body_profile();
#endif
#if MK61_CORE_NATIVE_HOT_PATHS
  test_native_hot_paths();
#endif
#if MK61_CORE_PACKED_AMK
  test_packed_amk();
#endif

  if(g_failures == 0) {
    std::printf("mk_math_self_test: ok\n");
    return 0;
  }
  std::printf("mk_math_self_test: %d failure(s)\n", g_failures);
  return 1;
}
