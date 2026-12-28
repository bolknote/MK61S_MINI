/* 
 * This file is part of the MK61S distribution (https://gitlab.com/vitasam/mk61s).
 * Copyright (c) 2020- vitasam.
 * 
 * Based on emu145 code from F.Lazarev:
 * https://github.com/fixelsan/emu145
 * 
 * This program is free software: you can redistribute it and/or modify  
 * it under the terms of the GNU General Public License as published by  
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but 
 * WITHOUT ANY WARRANTY; without even the implied warranty of 
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU 
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License 
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */
#ifndef _MK61EMU_H_
#define _MK61EMU_H_

#define MK_OK 0xFFFF
#define MK61EMU_VERSION_MAJOR 1
#define MK61EMU_VERSION_MINOR 2

#include <stdint.h>
#include "rust_types.h"
#include "mk61_plot.hpp"
#include <stdbool.h>
#include "firmware_optimization.hpp"

#ifndef MK61_CORE_BODY_PROFILE
  #define MK61_CORE_BODY_PROFILE 0
#endif
#ifndef MK61_CORE_PACKED_AMK
  #define MK61_CORE_PACKED_AMK 0
#endif
static  constexpr usize MK61_NOP= 0x54; // NOP
static  constexpr u8 MK61_EXCHANGE_DATA_WITH_MS = 0x55U;    // К 1 / К ПВ
static  constexpr u8 MK61_EXCHANGE_PROGRAM_WITH_MS = 0x56U; // К 2 / К ОД
static  constexpr u8 MK61_FAR_ADDRESS_PREFIX = 0x1FU;
static  constexpr u8 MK61_DISPLAY_PREFIX = 0x2FU;
static  constexpr usize MK61_CLASSIC_PROGRAM_STEPS = 105;
static  constexpr usize MK61_EXPANDED_PROGRAM_STEPS = MK61_CLASSIC_PROGRAM_STEPS + 7;
static  constexpr usize MK61_PROGRAM_STEPS_PER_PAGE = 7;
static  constexpr usize MK61_MEMORY_PAGE_TETRADES = 42;
// M2 contains the marker, communication channel and five stack words before
// the optional program/data reserve Ms.  The 16-page 112+RF configuration
// therefore exposes nine exchange pages: R0..R8 or 63 program steps.
static  constexpr usize MK61_M2_SYSTEM_PAGES = 7;
static  constexpr usize MK61_EXPANDED_MS_PAGES =
    MK61_EXPANDED_PROGRAM_STEPS / MK61_PROGRAM_STEPS_PER_PAGE -
    MK61_M2_SYSTEM_PAGES;
static  constexpr usize MK61_EXPANDED_MS_PROGRAM_STEPS =
    MK61_EXPANDED_MS_PAGES * MK61_PROGRAM_STEPS_PER_PAGE;
static constexpr  usize   MK61_CLASSIC_RING_SIZE       = 252 + 252 + 42 + 42 + 42;
static constexpr  usize   MK61_EXPANDED_RING_SIZE      = MK61_CLASSIC_RING_SIZE + 42;
static constexpr  usize   SIZE_RING_M                  = MK61_EXPANDED_RING_SIZE;
static constexpr  usize   MK61_LAST_PRG_STEP           = MK61_CLASSIC_PROGRAM_STEPS;
static constexpr  usize   OFFSET_IK1302_CLASSIC        = 252 + 42;
static constexpr  usize   OFFSET_IK1303_CLASSIC        = 252 + 42 + 42;
static constexpr  usize   OFFSET_IK1306_CLASSIC        = 252 + 42 + 42 + 42;
static constexpr  usize   OFFSET_IR2_1_1_CLASSIC       = 42 + 252 + 42 + 42 + 42;
static constexpr  usize   OFFSET_IK1302_EXPANDED       = 252 + 42 + 42;
static constexpr  usize   OFFSET_IK1303_EXPANDED       = 252 + 42 + 42 + 42;
static constexpr  usize   OFFSET_IK1306_EXPANDED       = 252 + 42 + 42 + 42 + 42;
static constexpr  usize   OFFSET_IR2_1_1_EXPANDED      = 42 + 42 + 252 + 42 + 42 + 42;

namespace ring_M {
  struct  K745 {
    const char  *NAME;
    const usize OFFSET;
  };
  static constexpr K745 IR2_1_0 = {"IR2.1_0", 0};
  static constexpr K745 IR2_2   = {"IR2.2",   42};
  static constexpr K745 IK130X  = {"IK130X",  42 + 42};

  static constexpr K745 IK1302_CLASSIC  = {"IK1302",  OFFSET_IK1302_CLASSIC};
  static constexpr K745 IK1303_CLASSIC  = {"IK1303",  OFFSET_IK1303_CLASSIC};
  static constexpr K745 IK1306_CLASSIC  = {"IK1306",  OFFSET_IK1306_CLASSIC};
  static constexpr K745 IR2_1_1_CLASSIC = {"IR2.1_1", OFFSET_IR2_1_1_CLASSIC};
  static constexpr K745 IK1302_EXPANDED  = {"IK1302",  OFFSET_IK1302_EXPANDED};
  static constexpr K745 IK1303_EXPANDED  = {"IK1303",  OFFSET_IK1303_EXPANDED};
  static constexpr K745 IK1306_EXPANDED  = {"IK1306",  OFFSET_IK1306_EXPANDED};
  static constexpr K745 IR2_1_1_EXPANDED = {"IR2.1_1", OFFSET_IR2_1_1_EXPANDED};
  static const K745 CLASSIC_CHIP[] = {IR2_1_0, IR2_2, IK1302_CLASSIC, IK1303_CLASSIC, IK1306_CLASSIC, IR2_1_1_CLASSIC};
  static const K745 EXPANDED_CHIP[] = {IR2_1_0, IR2_2, IK130X, IK1302_EXPANDED, IK1303_EXPANDED, IK1306_EXPANDED, IR2_1_1_EXPANDED};
  static constexpr usize CLASSIC_CHIP_COUNT = sizeof(CLASSIC_CHIP) / sizeof(CLASSIC_CHIP[0]);
  static constexpr usize EXPANDED_CHIP_COUNT = sizeof(EXPANDED_CHIP) / sizeof(EXPANDED_CHIP[0]);
  const K745* active_chips(void);
  usize active_chip_count(void);
} // пространство имён ring_M

typedef enum { 
  X1 = 0,
  X  = 1,
  Y  = 2,
  Z  = 3,
  T  = 4
} stack;

//enum enum_core61_stage {START, NEXT};

typedef enum
{
    MK61_OK = 0,
    MK61_ERROR
} MK61Result;

typedef enum
{
    NONE   = 0,
    RADIAN = 10,  // Р - радианы
    DEGREE = 11, // Г - градусы
    GRADE  = 12,  // ГРД - грады
    DEGREE_ERASE = 0xFF // Г - градусы установленные как стертое значение флеш (умолчание)
} AngleUnit;

typedef enum
{
    // Смещения в буфере RingM
    REG_X1  =   580 - 42 - 42,
    REG_X   =   580 - 42,
    REG_Y   =   580,
    REG_Z   =   622,
    REG_T   =   622 + 42
} StackRegister;

typedef uint32_t microinstruction_t; // 4-байтные микрокоманды
typedef uint32_t instruction_t;  // 4-байтные команды
typedef uint32_t io_t;
typedef uint32_t mtick_t;

typedef char mk61_register_position_t;

#define MK61_REGISTER_POSITIONS_COUNT       14
#define IK13_MTICK_COUNT                    42
#define IR2_MTICK_COUNT                     252

typedef mk61_register_position_t mk61_register_t[MK61_REGISTER_POSITIONS_COUNT];

typedef struct { // Структура микросхемы К145IИК302 
    uint32_t AMK;

    uint32_t  key_y, key_x, key_xm;
    uint32_t  displayed;
    uint32_t  comma;
    uint32_t  L, S, S1, P, T, MOD, flag_FC;

    uint8_t   R[IK13_MTICK_COUNT];
    uint8_t   ST[IK13_MTICK_COUNT];

    const uint8_t*  pAND_AMK1;                      // Заранее вычисленное смещение от микропрограмм для signal_I 27..35
    const uint8_t*  pAND_AMK;
    uint8_t*  pM;
}  IK1302;

/**
 * @brief Объект эмулятора МК-61
 */
#define INDICATOR_STRING_LENGTH				15
typedef struct {
    char m_indicator_str[INDICATOR_STRING_LENGTH];
    char m_stack_y_str[INDICATOR_STRING_LENGTH];
    char m_stack_z_str[INDICATOR_STRING_LENGTH];
    AngleUnit m_angle_unit;
} MK61Emu;

extern  IK1302  m_IK1302;
extern  u8      ringM[SIZE_RING_M];

namespace core_61 {

  // ПЗУ К145ИК содержит 256 командных слов на микросхему. Обработчик вызывается
  // непосредственно перед декодированием выбранного командного слова. Он может
  // просматривать или менять рабочие массивы R/ST микросхемы и подставить при
  // этой выборке другое командное слово, изменив replacement_address. Исходное
  // ПЗУ никогда не изменяется.
  enum class RomChip : u8 {
    IK1302 = 0,
    IK1303 = 1,
    IK1306 = 2
  };

  struct RomCommandHookContext {
    RomChip chip;
    u8 address;
    u8 replacement_address;
    u8* r;
    u8* st;
  };

  using RomCommandHook = void (*)(RomCommandHookContext& context, void* user_data);
  using RomCommandHookHandle = u32;

  static constexpr usize ROM_COMMAND_HOOK_CAPACITY = 8;
  static constexpr RomCommandHookHandle INVALID_ROM_COMMAND_HOOK = 0;

  // Обработчики команд МК-61 пользовательского уровня. В отличие от RomCommandHook,
  // они привязаны к коду, видимому калькулятору (например, 0xD7 = KIP7), а не
  // к внутреннему адресу ПЗУ К145ИК. Обратные вызовы BEFORE_EXECUTE могут заменить
  // код для этого выполнения. Обратные вызовы AFTER_EXECUTE работают после фиксации
  // видимого калькулятору состояния команды и могут безопасно менять его через
  // внешний API регистров.
  enum class Mk61CommandHookPhase : u8 {
    BEFORE_EXECUTE = 0,
    AFTER_EXECUTE = 1
  };

  enum class Mk61CommandSource : u8 {
    KEYBOARD = 0,
    PROGRAM = 1
  };

  struct Mk61CommandHookContext {
    Mk61CommandHookPhase phase;
    Mk61CommandSource source;
    u8 opcode;             // Исходный код, выданный клавиатурой или программой.
    u8 replacement_opcode; // Изменяется только в BEFORE; в AFTER содержит выполненный код.
    u32 sequence;          // Один идентификатор выполнения в BEFORE и AFTER.
  };

  using Mk61CommandHook = void (*)(Mk61CommandHookContext& context, void* user_data);
  using Mk61CommandHookHandle = u32;

  // M61 bind uses paired BEFORE/AFTER hooks: BEFORE consumes the keyboard
  // operation, AFTER enters the script only after the replacement NOP has
  // completed. Sixteen public slots therefore provide eight simultaneous
  // bindings without weakening the existing per-opcode fast path.
  static constexpr usize MK61_COMMAND_HOOK_CAPACITY = 16;
  static constexpr Mk61CommandHookHandle INVALID_MK61_COMMAND_HOOK = 0;

  #pragma pack(push, 4)
  struct bcd_value { // тип хранимое значение mk61 8 десятичных знаков мантисса, 2 знака порядок, два знака
      u32   mantissa;
      u16   signs_and_pow; // знак мантиссы, младшая и старшая цифры порядка, знак порядка
  };
  #pragma pack(pop)

  static constexpr  usize   CLASSIC_PROGRAM_STEP    =   MK61_CLASSIC_PROGRAM_STEPS;
  static constexpr  usize   MAX_PROGRAM_STEP        =   MK61_EXPANDED_PROGRAM_STEPS;
  static constexpr  usize   LAST_PROGRAM_STEP       =   MK61_LAST_PRG_STEP;
  static constexpr  usize   CODE_PAGE_BUFFER_SIZE   =   MAX_PROGRAM_STEP + 1;
  static constexpr  usize   COMMA_RUN_POSITION  =   11;
  extern    bool  edit_program;
  bool      expanded_program_is_on(void);
  void      set_expanded_program_mode(bool enable);
  usize     program_steps(void);
  usize     ring_size(void);
  usize     stack_address(stack reg);

  inline    isize get_ring_address(isize linear_address) {
    const isize cycle_x = ((linear_address % 7) == 0)?  linear_address : (linear_address - 7);
    return 41 + cycle_x * 6;
  }

  inline    void  clear_displayed(void) { m_IK1302.displayed = 0; }

  inline    u8    get_IPH(void)         { return  m_IK1302.R[34] & 0xF; }
  inline    u8    get_IPL(void)         { return  m_IK1302.R[31] & 0xF; }
  inline    u8    get_IP (void)         { return  get_IPH()*10 + get_IPL(); }
  inline    void  set_IP(u8 address)    { m_IK1302.R[34] = (address / 10) & 0xF; m_IK1302.R[31] = address % 10; }
  extern    u8    get_code(i32 addr);

  inline    bool  is_displayed(void)    { return (m_IK1302.displayed != 0); }
  inline    usize comma_position(void)  { return m_IK1302.comma; }
  inline    bool  is_RUN(void)          { return (comma_position() == COMMA_RUN_POSITION); }
  inline    bool  is_CALC(void)         { return (comma_position() != COMMA_RUN_POSITION); }

  extern    usize len_code_command(u8 cod);
  extern    void  set_code_page(const uint8_t* page);
  extern    void  get_code_page(uint8_t* page);
  extern    void  get_stack_register(stack reg, bcd_value &value);
  extern    void  set_stack_register(stack reg, const bcd_value *value);
  extern    void  clear_memory_registers(void);
  extern    bool  has_error(void);

  // Регистрирует независимые обработчики для любого сочетания микросхемы и адреса
  // команды ПЗУ. Несколько внешних обработчиков могут относиться к одной команде;
  // они выполняются в порядке регистрации и совместно используют replacement_address.
  // Изменение регистраций из обратного вызова отклоняется. Дескриптор удаляет
  // только собственную регистрацию. Счётчик учитывает лишь внешние обработчики.
  extern    RomCommandHookHandle register_rom_command_hook(
      RomChip chip, u8 address, RomCommandHook callback, void* user_data = nullptr);
  extern    bool unregister_rom_command_hook(RomCommandHookHandle handle);
  extern    usize registered_rom_command_hook_count(void);
  extern    u32 rom_command_instruction(RomChip chip, u8 address);

#if MK61_CORE_BODY_PROFILE
  // One command selects three microprogram bodies per chip: region 0 handles
  // microticks 0..26, region 1 handles 27..35, and region 2 handles 36..41.
  // The host profiler records the selected body before execution.  It is
  // intentionally absent from firmware when MK61_CORE_BODY_PROFILE == 0.
  static constexpr u8 BODY_PROFILE_REGION_COUNT = 3;
  static constexpr u8 BODY_PROFILE_MICROPROGRAM_COUNT = 128;
  extern void reset_body_profile(void);
  extern u64 body_profile_count(RomChip chip, u8 region, u8 microprogram);
  extern u64 body_profile_total(void);
#endif

#if MK61_CORE_NATIVE_HOT_PATHS
  enum class NativeHotPath : u8 {
    IK1306_ZERO_REGION1 = 0,
    IK1306_ZERO_REGION2,
    IK1306_ADD_S_REGION3,
    IK1306_ADVANCE_REGION3,
    IK1306_RESET_REGION3,
    IK1306_WAIT_REGION1,
    COUNT
  };
#if !defined(ARDUINO)
  // Runtime switching exists so the host test can execute the generic and
  // native implementations from the same saved state. It and the counters
  // are omitted from firmware, where a compiled native path stays enabled.
  extern void set_native_hot_paths_enabled(bool enabled);
  extern bool native_hot_paths_enabled(void);
  extern void reset_native_hot_path_counts(void);
  extern u64 native_hot_path_count(NativeHotPath path);
#endif
#endif

#if MK61_CORE_PACKED_AMK && !defined(ARDUINO)
  // Host-only switch for full-state differential testing. Firmware keeps the
  // selected implementation fixed so the hot path has no runtime branch.
  extern void set_packed_amk_enabled(bool enabled);
  extern bool packed_amk_enabled(void);
#endif

  // Регистрирует независимые обработчики видимых пользователю кодов МК-61.
  // Несколько обработчиков могут относиться к одному коду и фазе; они выполняются
  // в порядке регистрации и совместно используют replacement_opcode. Замена
  // применяется только в BEFORE_EXECUTE и не запускает внешние обработчики
  // заново для нового кода.
  extern    Mk61CommandHookHandle register_mk61_command_hook(
      u8 opcode,
      Mk61CommandHookPhase phase,
      Mk61CommandHook callback,
      void* user_data = nullptr);
  extern    bool unregister_mk61_command_hook(Mk61CommandHookHandle handle);
  extern    usize registered_mk61_command_hook_count(void);

  // Один лёгкий наблюдатель границ между командами, выбранными из памяти программы.
  // Возврат true просит текущий core_61::step() уступить управление до выполнения
  // кода по context.address. Следующий шаг снова видит ту же границу; владелец
  // отвечает за однократный обход, когда хочет продолжить эту команду.
  struct Mk61ProgramBoundaryContext {
    u8 address;
    u8 opcode;
  };

  using Mk61ProgramBoundaryHook =
      bool (*)(const Mk61ProgramBoundaryContext& context, void* user_data);

  extern    bool set_mk61_program_boundary_hook(
      Mk61ProgramBoundaryHook callback, void* user_data = nullptr);
  extern    void clear_mk61_program_boundary_hook(void);
  extern    bool program_boundary_yielded(void);

  // Создаёт снимок или восстанавливает всё рабочее состояние калькулятора
  // (кольцо стека, структуры трёх микросхем, флаги режима интерфейса, состояние
  // команд обработчиков и единицу угла). Буфер во владении вызывающей стороны
  // позволяет приостановленной ловушке M61 сосуществовать с частным буфером
  // необязательной математической подсистемы CORE. Представление намеренно
  // непрозрачно и допустимо только в том же запуске прошивки.
  // Холодный снимок хранит 4-битные регистры по два в байте, а внутренние
  // указатели — как проверяемые 16-битные смещения. Поэтому его размер одинаков
  // на MCU и host и не заставляет постоянно держать разложенный hot-state.
  static constexpr usize CONTEXT_BUFFER_SIZE = 840;
  struct alignas(8) ContextBuffer {
    u8 bytes[CONTEXT_BUFFER_SIZE];
  };

  // Математический backend CORE держит снимок лишь на время одного вызова,
  // ловушка M61 — до завершения обработчика. Эти режимы не должны пересекаться,
  // поэтому один явно арбитрируемый слот заменяет два постоянных буфера по
  // 1280 байт. Владелец обязан освободить полученный указатель тем же token.
  enum class ContextBufferOwner : u8 {
    MATH_CORE = 1,
    M61_TRAP,
    // Foreground profiling borrows the existing slot and restores the live
    // calculator before returning, avoiding destructive benchmark setup.
    BENCHMARK
  };

  extern    ContextBuffer* acquire_context_buffer(ContextBufferOwner owner);
  extern    ContextBuffer* owned_context_buffer(ContextBufferOwner owner);
  extern    bool release_context_buffer(ContextBufferOwner owner);

  extern    bool  save_context(ContextBuffer& out);
  extern    bool  restore_context(const ContextBuffer& saved);

  // В улучшенном режиме встроенный обработчик пользовательской команды распознаёт
  // код 3B (K RNG) и взводит однократный обработчик ПЗУ IK1306:A7. Новое семизначное
  // значение из инициализированного потока SplitMix записывается во временное слово
  // xi точно в момент чтения штатной командой. Видимые регистры заранее не меняются.
  extern    void  configure_random_seed(bool enable, u64 seed_material);
  extern    void  update_random_seed(u64 seed_material);
  extern    bool  random_seed_enabled(void);

  extern    void  enable(void);
  extern    void  step(void);

  // Горячие таблицы ядра могут жить во Flash либо занимать вытесняемый общий
  // workspace. Это наблюдаемая диагностика политики памяти, но не часть
  // сохраняемого состояния калькулятора.
  struct HotTableCacheSnapshot {
    usize bytes;
    u32 loads;
    u32 evictions;
    u32 flash_steps;
    u8 level;
    bool enabled;
    bool cached;
  };
  extern HotTableCacheSnapshot hot_table_cache_statistics(void);
  extern void reset_hot_table_cache_statistics(void);

  // возращает false - есть изменения в дисплейной строке/ true - нет изменений
  //  - дисплейный буфер buffer обновляется только измененным содержимым
  //  - display_symbols - массив набор символов замены знаков индикатора 
  extern    bool  update_indicator(char* buffer, const char* display_symbols);

  // The optional 112-step program mode accepts an absolute 0000..9999
  // address.  Bank zero is the ordinary calculator program; other 112-byte
  // banks are allocated only when first written or entered.
  static constexpr u16 EXTENDED_ADDRESS_LIMIT = 10000;
  static constexpr u8 EXTENDED_DISPLAY_CELLS = 12;
  extern u8 active_program_bank(void);
  extern void clear_extended_program_banks(void);
  extern bool read_absolute_program(u16 address, u8& opcode);
  extern bool write_absolute_program(u16 address, u8 opcode);

  // Screen state is independent of the arithmetic X register.  A null frame
  // means normal numeric rendering; otherwise each byte is A..G plus dot.
  extern const u8* segment_display_frame(void);
  extern u32 extended_display_revision(void);
  extern bool extended_display_auto(void);
  extern bool extended_display_segmented(void);
  extern u8 extended_display_cursor(void);
  // Leave every display-prefix view and resume the ordinary live X display.
  // Returns true when any persistent display-prefix state was changed.
  extern bool restore_standard_display(void);
  extern void publish_x_to_extended_display(void);
  extern bool extended_program_error(void);
  extern void clear_extended_program_error(void);
  // Published storage belongs to the core and remains valid until reset or
  // the next publication. The working frame is never visible to the UI.
  extern mk61_plot::Frame plot_frame(void);
  extern bool set_plot_size(mk61_plot::Size size);
}

/*
#ifdef __cplusplus
 extern "C" {
#endif
*/
void    MK61Emu_SetDisplayed(uint32_t value);
uint32_t MK61Emu_GetDisplayed(void);
int     MK61Emu_GetDisplayReg(void);
uint32_t MK61Emu_GetComma(void);
void    MK61Emu_SetKeyPress(const int key1, const int key2);
void    MK61Emu_Cleanup(void);
const u8* MK61Emu_UnpackRegster(u8 nReg, const u8 *pack_number);
void    MK61Emu_ReadRegister(int nReg, char* buffer, const char* display_symbols);

extern const char* read_stack_register(stack reg, char cvalue[15], const char* symbols_set);
extern bool write_stack_register(stack reg, char sign, const char cmantissa[8], isize pow);

usize   MK61Emu_Read_R_mantissa(usize nReg);
usize   MK61Emu_Read_X_as_byte(void);
bool    MK61Emu_IsRunning(void);

void    MK61Emu_SetCode(int addr, uint8_t data);
void    MK61Emu_ClearCodePage(void);

const char* MK61Emu_GetIndicatorStr(const char* display_symbols);
void MK61Emu_SetAngleUnit(AngleUnit angle);
AngleUnit MK61Emu_GetAngleUnit(void);

void  MK61Emu_get_1302_R(char* buff); // эксперимент
/*
#ifdef __cplusplus
}
#endif
*/
#endif
