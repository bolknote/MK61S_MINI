#include "config.h"

class_calc_config config;

#include <Arduino.h>
#include "stm32f4_gpio.hpp"
#include "rust_types.h"
#include "keyboard.h"
#include "m61_text.hpp"
#include "m61_keys.hpp"
#include "language_vm_resident.hpp"
#include "calculator_control.hpp"

using namespace kbd;

#include "display.hpp"
#if MK61_FIXED_CALCULATOR_FACE
#include "calculator_face.hpp"
#endif
#if defined(MK61_LCD1602_A00) || defined(MK61_LCD1602_A02) || \
    defined(MK61_OLED1602_WS0010)
#include "segment_lcd1602.hpp"
#endif
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
#include "segment_ws0010.hpp"
#endif
#include "manual_lifetime.hpp"
#include "lcd_gui.hpp"
#include "mnemo.hpp"
#include "startup_splash.hpp"
#include "entropy_pool.hpp"

#include "mk61emu_core.h"

#include "cross_hal.h"
#include "disasm.hpp"
#include "tools.hpp"
#include "runtime_safety.hpp"
#include "rtc_clock.hpp"
#include "rtc_idle_clock.hpp"
#include "sound_driver.hpp"
#include "classic_timer.hpp"
#include "compute_clock.hpp"
#include "dwt_profiler.hpp"
#include "crash_dump.hpp"
#include "resident_firmware.hpp"
#include "power_monitor.hpp"
#include "mpu_guard.hpp"
#include "independent_watchdog.hpp"
#include "idle_sleep.hpp"
#include "deep_idle.hpp"
#include "spi1_bus.hpp"
#include "shared_scratch.hpp"
#include "menu.hpp"
#include "development.hpp"
#include "focal.hpp"
#include "tinybasic.hpp"
#include "usb_mass_storage.hpp"
#include "usb_mode_handoff.hpp"
#include "virtual_fat.hpp"
#include "usb_power.hpp"
#include "usb_screen.hpp"

#include "ledcontrol.h"
using namespace led;

#include "debug.h"

// Аппаратно-зависимый конструктор запускается ниже, после входа в setup().
static manual_lifetime::Storage<MK61Display> mk61_lcd_storage;
MK61Display* main_lcd_pointer;

static class_menu mk61_menu((t_punct**) library_mk61::MENU,
                            library_mk61::MAIN_MENU_COUNT);

const  class_LCD_Label      MarkLabel(0, 0);
const  class_LCD_Label      XLabel(0, 1);

static  LCD_GRD_Label       GRDLabel;
static  key_mnenonic        MnemoLabel;

class_disassm_mk61 disassembler;

static constexpr t_time_ms  ANGLE_SAVE_UPDATE_MS   =   3000;  // Время (мс) для запуска процесса сохранения переключателя угловых единиц Р-ГРД-Г
static constexpr t_time_ms  IDLE_SIGNAL_DELAY_MS   = 300000;  // 5 минут до сигнала бездействия

t_time_ms   runtime_ms; // время последнего завершённого выполнения программы, ms

static  t_time_ms   idle_signal_at;
static  DeferredSave angle_save;

static  bool        YZ_ZT;
static  bool        lcd_hooked;
static  bool        need_draw_lock_message;
static  bool        calculator_display_dirty;
static  t_time_ms   maximum_next_lcd_update;
#if defined(MK61_LCD1602_A00) || defined(MK61_LCD1602_A02) || \
    defined(MK61_OLED1602_WS0010)
static bool        segment_lcd_active;
static u32          segment_lcd_revision = ~0UL;
#endif
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
static bool        segment_ws_graphics_active;
static u32          segment_ws_revision = ~0UL;

void release_segment_ws_graphics(void) {
  if(!segment_ws_graphics_active) return;
  if(main_lcd().ws0010GraphicsOwner() == ws0010::GraphicsOwner::API)
    (void) main_lcd().endWs0010Graphics();
  segment_ws_graphics_active = false;
  segment_ws_revision = ~0UL;
}
#else
static void release_segment_ws_graphics(void) {}
#endif
//static  bool        mk61_edit_program;

extern const char terminal_symbols[16] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '-', 'L', 'C', '\303', 'E', ' '
};

extern const char display_symbols[16] = {
    'O', '1', '2', '3', '4', '5', '6', '7', '8', '9', '-', 'L', 'C', G_RUS, 'E', ' '
};
                                       //0123456789ABCD
char        display_text[15];          //-12345678.-12

#include "terminal_script_backend.hpp"
#ifdef SERIAL_OUTPUT
  #include "terminal.hpp"
  static class_terminal terminal{class_terminal::ColdStart{}};
#endif

#ifdef MK61_EXTENDED
  static bool first_key_clean_upline;
#endif

static runtime_safety::Deadline auto_start;

void key_press_handler(i32 keycode);
void idle_signal_reset(void);
void idle_signal_poll(void);

static void mix_rtc_startup_snapshot(u8 snapshot_index) {
  rtc_clock::StartupSnapshot snapshot = {};
  if(!rtc_clock::startup_snapshot(snapshot)) return;
  entropy_pool::note_rtc_snapshot(
    snapshot_index,
    rtc_clock::startup_calendar_material(snapshot),
    rtc_clock::startup_phase_material(snapshot));
}

static void persist_retained_crash_dump(void) {
#if MK61_CRASH_DUMP_SUPPORTED
  crash_dump_format::Record record = {};
  if(!crash_dump::copy(record)) return;

  #ifdef SERIAL_OUTPUT
    Serial.print("CRASH retained seq=");
    Serial.print(record.sequence);
    Serial.print(" exception=");
    Serial.print(crash_dump_format::exception_name(record.exception_number));
    Serial.print(" reset=0x");
    Serial.println(crash_dump::boot_reset_flags(), HEX);
  #endif

  if(crash_dump::persisted() || !program_store::ready()) return;
  shared_scratch::Lease scratch(
      shared_scratch::Owner::TERMINAL_TRANSFER,
      program_store::MAX_MK61_TEXT_SIZE);
  if(!scratch.ok()) return;

  const u16 length = crash_dump::format_report(
      record, scratch.data(), scratch.size());
  if(length == 0) return;

  char name[16];
  // ProgramType::TEXT сам добавляет .txt в виртуальном каталоге C6.
  snprintf(name, sizeof(name), "CRASH%lu",
           (unsigned long) (record.sequence & 3U));
  if(!program_store::write_file(
         program_store::ROOT_ID, program_store::INVALID_ID,
         program_store::ProgramType::TEXT, name,
         scratch.data(), length)) return;
  (void) crash_dump::mark_persisted();
  #ifdef SERIAL_OUTPUT
    Serial.print("CRASH auto-saved ");
    Serial.print(name);
    Serial.print(" bytes=");
    Serial.println(length);
  #endif
#endif
}

// CDC and MSC share one USB device.  The terminal needs its initial start at
// boot and a restart only after Serial.end() has actually handed that device
// to MSC.  A preparation failure leaves CDC alive; starting it again from its
// own command handler wedges the endpoint while the tty node remains present.
static usb_mode_handoff::TerminalLifecycle usb_terminal_lifecycle;
static constexpr u32 USB_CLASS_DISCONNECT_SETTLE_MS = 250U;

u32 usb_terminal_generation(void) {
  return usb_terminal_lifecycle.generation();
}

bool usb_start_mass_storage_mode(void) {
  usb_screen::cancel();
  usb_mass_storage::note_startup_stage(700U);
  if(!program_store_suspend_font_for_usb()) {
    virtual_fat::report_startup_failure(9, "font-suspend");
    return false;
  }
  usb_mass_storage::note_startup_stage(701U);
  // APP decoding, C6 recovery and cache acquisition can be comparatively
  // expensive and can fail.  Keep CDC alive throughout that phase so failure
  // remains observable and recoverable; only the actual USB class handoff is
  // allowed to happen after Serial.end().
  if(!usb_mass_storage::prepare()) {
    usb_mass_storage::note_startup_stage(702U);
    return false;
  }
  usb_mass_storage::note_startup_stage(703U);

  #if defined(SERIAL_OUTPUT) && defined(USBCON) && defined(USBD_USE_CDC)
    Serial.end();
    usb_terminal_lifecycle.cdc_stopped();
    // A short logical stop is not enough on every host.  Keep the pull-up
    // absent long enough for macOS to retire the CDC interface before the
    // same peripheral reappears with the MSC descriptor.
    delay(USB_CLASS_DISCONNECT_SETTLE_MS);
  #endif
  return usb_mass_storage::init();
}

bool usb_start_terminal_mode(void) {
  usb_mass_storage::note_startup_stage(710U);
  const bool clean_exit = usb_mass_storage::deinit();
  usb_mass_storage::note_startup_stage(711U);
  program_store_restore_font_after_usb();
  usb_mass_storage::note_startup_stage(712U);
  const bool start_terminal =
      usb_terminal_lifecycle.consume_start_required();

  #ifdef SERIAL_OUTPUT
    if(start_terminal) {
      // The reverse class switch needs the same observable disconnect.  In
      // particular, do not let the new CDC endpoint inherit a still-live tty
      // node from the preceding MSC generation.
      delay(USB_CLASS_DISCONNECT_SETTLE_MS);
      terminal.init(false);
      dbgln(MINI, FIRMWARE_VER);
    }
  #endif
  usb_mass_storage::note_startup_stage(713U);
  return clean_exit;
}

/* =============================    Переменные расширенного набора команд    ================================== */
struct {
  u8          code;
  t_time_ms   time;
} ext_command;

enum  ext_run_stop {ENOP=0, WAIT_02, WAIT_05, WAIT_1, WAIT_2, WR_R10, RD_R10};

static  u8  ext61_program[core_61::CODE_PAGE_BUFFER_SIZE];
//static  u8  ext61_reg[16][8+1+2+1];
static  core_61::bcd_value  ext61_reg[16];

static  constexpr char  XP10[8] = {'x', '-', '>', P_RUS, '1', '0', ' ', 0};
static  constexpr char  PX10[8] = {P_RUS, '-', '>', 'x', '1', '0', ' ', 0};
static  constexpr i32   COUNT_EXT_COMMAND = 7;
const   char* const mnemo[COUNT_EXT_COMMAND] = {"empty ", "0.2 sec", "0.5 sec", "1.0 sec", "2.0 sec", XP10, PX10};
/*===============================================================================================================*/

static void service_m61_controls(void);
void mk61_display_refresh(void);
void idle_main_process(void);

void reset_ext_program_state(void) {
  memset(&ext61_program, 0, sizeof(ext61_program));
  ext_command.code = 0;
  auto_start.clear();
}

#include  "automate.hpp"

void reinit_mk61_calculator_state(void) {
  release_segment_ws_graphics();
  classic_timer::synchronize(false);
  const AngleUnit selected_angle = MK61Emu_GetAngleUnit();
  reset_ext_program_state();
  memset(&ext61_reg, 0, sizeof(ext61_reg));
  mk61_sending_keycode = MK61_REQUEST_BASE_LOOP;
  YZ_ZT = true;
  lcd_hooked = false;
  need_draw_lock_message = false;
  kbd::clear_hold_key();
  kbd::clear_immediate_presses();
  // Reinit also discards the ordinary program track. Release every far-bank
  // slot before the core clears its active track, or the 32-slot pool can stay
  // exhausted across otherwise clean calculator sessions.
  core_61::clear_extended_program_banks();
  core_61::enable();
  MK61Emu_SetAngleUnit(selected_angle);
  display_text[0] = (char) -1;
  calculator_display_dirty = true;
}

void lcd_std_display_redraw(void) { // Принудительная отрисовка стандартного экрана MK61s_mini
    MK61DisplayUpdate update(main_lcd());
    main_lcd().endUiText();
    release_segment_ws_graphics();
    // Меню, просмотрщики и часы могут временно занимать пользовательские
    // символы LCD1602 A00. Перед возвратом к калькулятору восстанавливаем
    // штатную CGRAM, иначе, например, код П (слот 1) рисует чужой глиф.
    // Они также могут оставить аппаратный cursor/blink включённым. На WS0010
    // такой курсор накладывается на последний символ мнемоники и превращает
    // обычную F в посторонний составной знак; стандартный экран курсором не
    // пользуется и обязан нормализовать это состояние на каждом возврате.
    main_lcd().cursorOff();
#if defined(MK61_LCD1602_A00) || defined(MK61_LCD1602_A02) || \
    defined(MK61_OLED1602_WS0010)
    if(core_61::extended_display_segmented() && !core_61::edit_program &&
       !core_61::plot_frame().pixels) {
      // Keep normal calculator labels out of the segment view. Character
      // panels borrow CGRAM; a qualified WS0010 uses GDRAM instead.
      main_lcd().clear();
      segment_lcd_revision = ~0UL;
      mk61_display_refresh();
      return;
    }
    segment_lcd_active = false;
#endif
    lcd_ru::restore_default_font();
    main_lcd().clear();
    GRDLabel.print(MK61Emu_GetAngleUnit());
    display_text[0] = (char) -1;
    if(core_61::is_RUN()) {
      main_lcd().setCursor(0, 0); main_lcd().print("RUN");
    }
    mk61_display_refresh();
}

#if defined(MK61_DISPLAY_LCD1602)
// Eight slots are just enough for a continuous 40x8 logical strip. Use
// ROM letters for the angle while CGRAM contains the graph instead of Cyrillic.
static void draw_calculator_plot(mk61_plot::Frame frame) {
  auto& lcd = main_lcd();
  const u32 revision = core_61::extended_display_revision();
  const bool running = core_61::is_RUN();
  static bool was_running;
  const bool changed = was_running != running;
  was_running = running;
#if MK61_ENABLE_USB_SCREEN
  if(lcd.usbScreenActive()) {
    if(!segment_lcd_active || segment_lcd_revision != revision)
      lcd.setUsbCalculatorPlot(frame.pixels);
    segment_lcd_revision = revision;
    segment_lcd_active = true;
    return;
  }
#endif
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
  if(lcd.ws0010GraphicsOwner() != ws0010::GraphicsOwner::NONE &&
     !segment_ws_graphics_active) return;
  if(segment_ws_graphics_active && !changed && segment_ws_revision == revision &&
     lcd.ws0010GraphicsOwner() == ws0010::GraphicsOwner::API) return;
  if(changed) release_segment_ws_graphics();
#else
  if(segment_lcd_active && !changed && segment_lcd_revision == revision) return;
#endif
  lcd.setCursor(0, 0);
  lcd.print(running ? "RUN  " : "     ");
  const auto angle = MK61Emu_GetAngleUnit();
  lcd.setCursor(6, 0);
  lcd.print(angle == RADIAN ? "RAD" : angle == DEGREE ? "DEG" : "GRD");
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
  u8 bitmap[segment_ws0010::FRAME_BYTES] = {};
  if(!lcd.copyTextBitmap(bitmap, sizeof(bitmap), 0, 1)) return;
  memcpy(bitmap + segment_ws0010::WIDTH, frame.pixels, segment_ws0010::WIDTH);
  if(lcd.showWs0010GraphicsFrame(bitmap, sizeof(bitmap))) {
    segment_ws_graphics_active = true;
    segment_ws_revision = revision;
  } else if(lcd.ws0010GraphicsOwner() == ws0010::GraphicsOwner::API) {
    (void)lcd.endWs0010Graphics();
    segment_ws_graphics_active = false;
  }
#else
  for(u8 slot = 0; slot < 8; ++slot) {
    u8 rows[8];
    frame.glyph(slot, rows);
    lcd.createChar(slot, rows);
  }
  lcd.setCursor(0, 1);
  lcd.print("    ");
  for(u8 slot = 0; slot < 8; ++slot) lcd.write(slot);
  lcd.print("    ");
  segment_lcd_active = true;
  segment_lcd_revision = revision;
#endif
}
#endif

void mk61_display_refresh(void) {
  MK61_PROFILE_SCOPE(dwt_profiler::Point::DISPLAY_UPDATE);
  MK61DisplayUpdate update(main_lcd());
#if defined(MK61_DISPLAY_LCD1602)
  const auto graph = core_61::plot_frame();
  if(graph.pixels) {
    draw_calculator_plot(graph);
    return;
  }
#endif
#if defined(MK61_LCD1602_A00) || defined(MK61_LCD1602_A02) || \
    defined(MK61_OLED1602_WS0010)
  if(core_61::extended_display_segmented() && !core_61::edit_program) {
    const u8* masks = core_61::segment_display_frame();
    const u32 revision = core_61::extended_display_revision();
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
    if(segment_ws_graphics_active &&
       main_lcd().ws0010GraphicsOwner() != ws0010::GraphicsOwner::API) {
      segment_ws_graphics_active = false;
      segment_ws_revision = ~0UL;
    }
    if(!segment_ws_graphics_active &&
       main_lcd().ws0010GraphicsOwner() != ws0010::GraphicsOwner::NONE)
      return; // A diagnostic or another API session owns the panel.
    if(masks != nullptr && main_lcd().supportsWs0010Graphics() &&
       !main_lcd().usbScreenActive() &&
       (segment_ws_graphics_active ||
        main_lcd().ws0010GraphicsOwner() == ws0010::GraphicsOwner::NONE)) {
      if(!segment_ws_graphics_active || revision != segment_ws_revision) {
        if(segment_lcd_active) {
          // A prior USB/unqualified character fallback may have replaced
          // CGRAM. Restore calculator glyphs before handing GDRAM ownership
          // to the segment renderer and later returning to ordinary UI.
          lcd_ru::restore_default_font();
          segment_lcd_active = false;
        }
        u8 bitmap[segment_ws0010::FRAME_BYTES];
        segment_ws0010::render(masks, bitmap);
        if(main_lcd().showWs0010GraphicsFrame(bitmap, sizeof(bitmap))) {
          segment_ws_graphics_active = true;
          segment_ws_revision = revision;
          segment_lcd_active = false;
        } else if(main_lcd().ws0010GraphicsOwner() ==
                  ws0010::GraphicsOwner::API) {
          // A partial graphics transaction may have left G/C selected.
          (void) main_lcd().endWs0010Graphics();
        }
      }
      if(segment_ws_graphics_active) return;
    }
    release_segment_ws_graphics();
#endif
    if(masks != nullptr &&
       (!segment_lcd_active || revision != segment_lcd_revision)) {
      if(!segment_lcd_active) main_lcd().clear();
      const segment_lcd1602::Plan frame = segment_lcd1602::plan(masks);
      for(u8 slot = 0; slot < frame.custom_count; ++slot) {
        u8 rows[8];
        segment_lcd1602::custom_rows(frame.custom_masks[slot], rows);
        main_lcd().createChar(slot, rows);
      }
      main_lcd().setCursor(0, 0);
      main_lcd().print(frame.overflow_count ? "SEG!" : "    ");
      main_lcd().setCursor(0, 1);
      for(u8 cell = 0; cell < segment_lcd1602::CELLS; ++cell)
        main_lcd().write(frame.characters[cell]);
      for(u8 cell = segment_lcd1602::CELLS; cell < main_lcd().cols(); ++cell)
        main_lcd().write((u8) ' ');
      segment_lcd_active = true;
      segment_lcd_revision = revision;
    }
    return;
  }
#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
  if(segment_ws_graphics_active) {
    release_segment_ws_graphics();
    lcd_ru::restore_default_font();
    main_lcd().clear();
    GRDLabel.print(MK61Emu_GetAngleUnit());
    display_text[0] = (char) -1;
  }
#endif
  if(segment_lcd_active) {
    segment_lcd_active = false;
    lcd_ru::restore_default_font();
    main_lcd().clear();
    GRDLabel.print(MK61Emu_GetAngleUnit());
    display_text[0] = (char) -1;
  }
#endif
#if MK61_FIXED_CALCULATOR_FACE
  // The core still writes its canonical two-row model.  UC1609 presents that
  // model as a twelve-position calculator face with its own font choice,
  // independent of the UI font and external FMK files.
  main_lcd().beginCalculatorFace();
  calculator_face::setPlotFrame(core_61::plot_frame().pixels);
  calculator_face::setSegmentFrame(core_61::segment_display_frame());
  static u32 last_rendered_extended_display_revision = ~0UL;
  const u32 revision = core_61::extended_display_revision();
  if(revision != last_rendered_extended_display_revision) {
    last_rendered_extended_display_revision = revision;
    main_lcd().invalidateCalculatorFace();
  }
#endif
  // Обновление дисплея МК61, если изменилась информация на экране
    if(!core_61::update_indicator(&display_text[0], display_symbols)) {
      if(core_61::edit_program) { // калькулятор в режиме редактирования программы МК61 (ПРГ)
        const i32 back_step = core_61::get_IP() - 1;
        for(int i = 0; i < 3; i++) {
          const i32 program_step = back_step - i;
          if(program_step < 0 || program_step >= (i32) core_61::program_steps()) continue;
          const i32 code = core_61::get_code(core_61::get_ring_address(program_step));
          if(code == 0x50 && ext61_program[program_step] != 0) { // Есть код расширения режима старт/стоп!
            display_text[0 + i*3] = LCD_RT_ARROW_CHAR; 
          }
        }
      }
      XLabel.print(display_text);
      const u8 indicator_end = main_lcd().cursorX();
      for(u8 x = indicator_end; x < main_lcd().cols(); x++) {
        main_lcd().write(' ');
      }
      dbgln(MINI, "[mk61_display_refresh] ", display_text);
    }

  // вывод содержимого счетчика команд в режимем CALC, для отладки по ПП
    if(core_61::is_CALC()) { // Режим CALC работа с калькулятором в диалоговом режиме
      disassembler.print();
    }
}

void inline lcd_stack_output(void) {
  MK61DisplayUpdate update(main_lcd());
  char cvalue[15];
  cvalue[14] = 0;

  main_lcd().clear();
  if(main_lcd().rows() >= 4) {
      main_lcd().setCursor(0,0); main_lcd().print("T "); main_lcd().print(read_stack_register(stack::T, cvalue, display_symbols));
      main_lcd().setCursor(0,1); main_lcd().print("Z "); main_lcd().print(read_stack_register(stack::Z, cvalue, display_symbols));
      main_lcd().setCursor(0,2); main_lcd().print("Y "); main_lcd().print(read_stack_register(stack::Y, cvalue, display_symbols));
      main_lcd().setCursor(0,3); main_lcd().print("X "); main_lcd().print(read_stack_register(stack::X, cvalue, display_symbols));
  } else if(YZ_ZT) {
      main_lcd().setCursor(0,1); main_lcd().print("Y "); main_lcd().print(read_stack_register(stack::Y, cvalue, display_symbols));
        //MK61Emu_GetStackStr(StackRegister::REG_Y, display_symbols));
      main_lcd().setCursor(0,0); main_lcd().print("X1"); main_lcd().print(read_stack_register(stack::X1, cvalue, terminal_symbols));
        //MK61Emu_GetStackStr(StackRegister::REG_Z, display_symbols));
      YZ_ZT = false;  // флаг чередования вывода пар регистров YZ или ZT -> ZT
  } else {
      main_lcd().setCursor(0,0); main_lcd().print("T "); main_lcd().print(read_stack_register(stack::T, cvalue, display_symbols));
        //MK61Emu_GetStackStr(StackRegister::REG_T, display_symbols));
      main_lcd().setCursor(0,1); main_lcd().print("Z "); main_lcd().print(read_stack_register(stack::Z, cvalue, display_symbols));
        //MK61Emu_GetStackStr(StackRegister::REG_Z, display_symbols));
      YZ_ZT = true;   // флаг чередования вывода пар регистров YZ или ZT -> YZ
  }
  //main_lcd().print("Z "); main_lcd().print(read_stack_register(stack::Z, cvalue, display_symbols));
}

#if defined(ARDUINO_ARCH_STM32) && defined(__GNUC__) && !defined(__clang__) && \
    (defined(STM32F401xC) || defined(STM32F401xE) || defined(STM32F411xE))
// Keep cold boot scratch off main's frame for the entire foreground lifetime.
__attribute__((noinline))
#endif
MK61_F401_COLD_BOOT
void setup() {
  crash_dump::initialize();
  dwt_profiler::initialize();
  // Сверхранний ESC уже был обработан из .preinit_array. Проверка resident
  // идёт до дисплея, C9, USB и watchdog; повреждённый release образ может
  // только оставить компактный breadcrumb и уйти через тот же ROM DFU путь.
  resident_firmware::enforce_or_dfu();
  #ifdef SERIAL_OUTPUT
    terminal.boot_defaults();
  #endif
  terminal_script_backend::boot_defaults();
  power_monitor::initialize();
  crash_dump::update_runtime(crash_dump::RUNTIME_BOOT, 1, 0);

  #if !MK61_EARLY_DFU_SUPPORTED
    // Резервный путь для других STM32. На F401/F411 ESC уже проверен прямым
    // доступом к GPIO до HAL, тактового дерева, USB CDC и входа в setup().
    const bool dfu_reboot_requested = early_dfu::consume_request();
    stm32f4_gpio::configure(PIN_KBD_COL0, INPUT_PULLDOWN);
    stm32f4_gpio::configure(PIN_KBD_ROW0, OUTPUT);
    stm32f4_gpio::write(PIN_KBD_ROW0, HIGH);
    const bool dfu_requested = dfu_reboot_requested ||
        stm32f4_gpio::read(PIN_KBD_COL0) != LOW;
  #endif

  // В mini V2 линия PC15 используется как DB7 ЖКИ. Сохранённый после сброса
  // LSE необходимо отключить до конструктора LiquidCrystal: он начинает
  // обращаться к выводам и посылать команды уже внутри конструктора.
  rtc_clock::prepare_display_gpio();
  #if defined(MK61_DISPLAY_LCD1602) && (defined(REVISION_V2) || defined(REVISION_V3))
    stm32f4_gpio::write(PIN_LCD_RW, LOW);
    stm32f4_gpio::configure(PIN_LCD_RW, OUTPUT);
  #endif
  #if defined(MK61_DISPLAY_LCD1602) && defined(REVISION_V2)
    stm32f4_gpio::write(PIN_LCD_DB7, LOW);
    stm32f4_gpio::configure(PIN_LCD_DB7, OUTPUT);
  #endif

  // F401/F411 попадает сюда только при обычной загрузке: сверхаварийный ESC
  // принципиально не зависит от конструктора или исправности дисплея.
  main_lcd_pointer = &mk61_lcd_storage.construct();
  main_lcd().begin(lcd_display::COLS, lcd_display::DEFAULT_ROWS);
  crash_dump::update_runtime(crash_dump::RUNTIME_BOOT, 2, millis());

  #if !MK61_EARLY_DFU_SUPPORTED
    if(dfu_requested) {
      DFU_enter_bootloader();
      return;
    }
  #endif

  (void) mpu_guard::initialize();

  // Эти конструкторы обращаются к Arduino/STM32 объектам или периферийным
  // описателям. Запускаем их только для обычной загрузки и после premain.
  sound_driver_construct();
  classic_timer::construct();
  #ifdef SPI_FLASH
    construct_external_flash();
  #endif

  led::init();
  #ifdef SPI_FLASH
      init_external_flash();
  #endif
  // Choose the PLL before USB and the timer prescalers are initialized.
  // COMPUTE requests subsequently change dividers only. Offline profiles
  // leave USB disabled until a USB-capable profile is selected and reset.
  // Read only the scalar clock fields here. Loading all settings can load a font APP
  // and poll background services, which need the timers and USB below.
  (void) compute_clock::configure(compute_clock::normalize(
      compute_clock::platform(), read_compute_clock_profile()));
  sound_driver_init(PIN_BUZZER);
  classic_timer::initialize();
  usb_start_terminal_mode();
  crash_dump::update_runtime(crash_dump::RUNTIME_BOOT, 3, millis());
  dbgln(MINI, "ESC unpressed!");

  persist_retained_crash_dump();
  crash_dump::update_runtime(crash_dump::RUNTIME_BOOT, 4, millis());

  library_mk61::load_settings_state();
  rtc_clock::init();

  //  kbd::test();
  kbd::init();

  dbgln(SPIROM, "LCD init: ready");
  main_lcd().setTextProfile(library_mk61::display_text_profile());

  entropy_pool::begin();
  mix_rtc_startup_snapshot(0);

  // Обычная заставка показывается только при штатной загрузке. DFU-ветка выше
  // выводит собственное короткое сообщение и сразу передаёт управление
  // системному загрузчику.
  static_assert(lcd_display::COLS == startup_splash::COLS, "Splash width must match display width");
  #if defined(MK61_DISPLAY_LCD1602)
    static_assert(lcd_display::ROWS == startup_splash::ROWS, "Splash height must match LCD height");
  #else
    static_assert(startup_splash::ROWS <= lcd_display::MIN_ROWS, "Splash must fit every graphics text profile");
  #endif
  static_assert(sizeof(FULL_MODEL_NAME) == startup_splash::COLS + 1, "Model name must fill one display row");
  static_assert(sizeof(FIRMWARE_VER) == startup_splash::COLS + 1, "Firmware version must fill one display row");
  startup_splash::show(main_lcd(), FULL_MODEL_NAME, FIRMWARE_VER,
                       startup_splash::EscapePolicy::ALLOW_SKIP);

  entropy_pool::finish_startup();
  mix_rtc_startup_snapshot(1);

 //---  Настройка отрисовки экрана
  lcd_hooked = false;               // экран не перeхвачен
  need_draw_lock_message = true;    // флаг уже отрисованного сообщения блокировки ядра

  #ifdef MK61_EXTENDED
    first_key_clean_upline = false;
  #endif

  const class_LCD_fonts lcd_fonts;
  lcd_fonts.load();
  main_lcd().clear();

  // FOCAL/TinyBASIC initialize their complete runtime on the first fresh
  // workspace acquisition. Eagerly touching both here would leave one
  // language resident and prevent the optional core-table cache from using an
  // otherwise idle workspace immediately after boot.

 // Запуск эмулятора MK61
  // Здесь только восстанавливаем значение. Не печатаем его отдельным
  // текстовым кадром: на UC1609 такой кадр после заставки успевал показать
  // маленький `0` до первого обновления сегментного индикатора.
  (void) load_grade_switch();

  YZ_ZT = true;
  angle_save.schedule(millis(), ANGLE_SAVE_UPDATE_MS);

  reset_ext_program_state();
  memset(&ext61_reg, 0, sizeof(ext61_reg));
  dbgln(EXT_RUN, "Extended register sizeof = ", sizeof(ext61_reg));

  core_61::enable();
  entropy_pool::configure_calculator(library_mk61::random_mode_is_mk61s());
  // setup() обязан передать экран калькулятору сам. Ожидание первого шага или
  // нажатия оставляло на дисплее текстовый shadow заставки; принудительный
  // redraw атомарно включает fixed calculator face и рисует исходный ноль.
  lcd_std_display_redraw();
  sound_startup();
  sound_poll();
  idle_signal_reset();

  // При загрузке инициализация хранилища может использовать индикатор дисковой
  // активности после заставки. Освобождаем индикатор здесь, когда готовы все
  // подсистемы запуска.
  led::blink_stop();

  (void) independent_watchdog::initialize(millis());
  dbgln(MINI, "ON");
  crash_dump::update_runtime(
      crash_dump::RUNTIME_CALCULATOR, (u32) core_61::get_IP(), millis());
}

//===================================================================
//         Редактирование расширения программы МК61
//===================================================================
void  edit_extend_program(void) { 
  release_segment_ws_graphics();
  const i32 back_step = core_61::get_IP() - 1;
  if(back_step < 0 || back_step >= (i32) core_61::program_steps()) return;
  if(core_61::get_code(core_61::get_ring_address(back_step)) != 0x50) return;

  i32 ext_code = ext61_program[back_step];
  if(!runtime_safety::valid_index(ext_code, COUNT_EXT_COMMAND)) ext_code = ENOP;
  while(true) {
    {
      MK61DisplayUpdate update(main_lcd());
      main_lcd().setCursor(0, 0); main_lcd().print(">          "); main_lcd().print(mnemo[ext_code]);
    }

    const i32 last_key_code = kbd::get_key_wait();
    if(last_key_code == KEY_ESC) break;
    if(last_key_code == KEY_OK) {
      ext61_program[back_step] = ext_code;
      break;
    }
    switch(last_key_code) {
      case  KEY_LEFT:
          if(ext_code > 0) ext_code--;
        break;
      case  KEY_RIGHT:
          if(ext_code < (COUNT_EXT_COMMAND - 1)) ext_code++;
        break;
    }
  }

  lcd_std_display_redraw();
}

void  entry_programm_mode(void) { // Вход в режим ПРГ - событие генерируется key_mnemonics
  release_segment_ws_graphics();
  // Мнемоники ПРГ сразу используют штатные CGRAM-коды (в частности П = 1),
  // не проходя через lcd_std_display_redraw().
  lcd_ru::restore_default_font();
  core_61::edit_program = true;
  dbgln(MINI, "AVT -> PRG");
  disassembler.enable();
}

void exit_auto_mode(void) { // Выход из режима ПРГ - событие генерируется key_mnemonics
  core_61::edit_program = false;
  dbgln(MINI, "AVT -> PRG");
  if(!config.disassm) disassembler.disable(); // Если в конфиге не включен "ВСЕГДА"
}

static bool select_angle_unit(i32 keycode, bool draw_labels) {
  AngleUnit angle;
  switch(keycode) {
    case KEY_DEGREE: angle = DEGREE; break;
    case KEY_GRADE:  angle = GRADE;  break;
    case KEY_RADIAN: angle = RADIAN; break;
    default: return false;
  }

  MK61Emu_SetAngleUnit(angle);
  if(draw_labels) GRDLabel.print(angle);
  angle_save.schedule(millis(), ANGLE_SAVE_UPDATE_MS);
  return true;
}

static bool select_m61_angle_unit(i32 keycode) {
  MK61Display& display = main_lcd();
  const u8 cursor_x = display.cursorX();
  const u8 cursor_y = display.cursorY();
  const bool selected = select_angle_unit(keycode, true);
  display.setCursor(cursor_x, cursor_y);
  return selected;
}

void key_press_handler(i32 keycode) {
  if(!runtime_safety::valid_index(keycode, keyboard_core::KEY_COUNT)) return;
  if(keycode == KEY_USER_PRESS && !core_61::edit_program) return;

  const TMK61_cross_key cross_key = KeyPairs[keycode];  // трансляция кода клавиши в координаты клавиши mk61

  dbg(KBD, "x,y = ", cross_key.x, ",", cross_key.y); dbghex(KBD, " scancode $", keycode); dbgln(KBD, " -> mk61");

  //keyboard.reset_scan_line();  // Для ускорения опроса клавиатуры - переход к первой линии сканирования
  
  MnemoLabel.print(keycode);

  #ifdef MK61_EXTENDED
    first_key_clean_upline = false; // снимем флажок первого нажатия
  #endif
  if(select_angle_unit(keycode, true)) return;
  if(cross_key.as_u16() != NON.as_u16()) {
    MK61Emu_SetKeyPress(cross_key.x, cross_key.y); // передача нажатия в MK61s
  }
}

inline void monitor_switch_angle_unit(t_time_ms now) {
  if(!angle_save.due(now)) return;
  angle_save.clear();

  const AngleUnit new_angle = MK61Emu_GetAngleUnit();
  const AngleUnit old_angle = read_stored_grade_switch();
  
  if(old_angle != new_angle) { // Сохраним состояние переключателя градусной меры
    store_grade_switch(new_angle);
    dbgln(MINI, "store switch from ", old_angle, " to ", new_angle);
  }
}

inline void mk61_process(void) {
  compute_clock::Scope computation(compute_clock::active_profile() &&
      (core_61::is_RUN() || !mk61_calculator_is_idle()));
  static bool m61_display_was_owned = false;
  static u32 last_extended_display_revision = 0;
  const u32 display_revision = core_61::extended_display_revision();
  if(display_revision != last_extended_display_revision) {
      last_extended_display_revision = display_revision;
      calculator_display_dirty = true;
  }
  mk61_automate();
  if(core_61::is_displayed()) {
      core_61::clear_displayed();
      calculator_display_dirty = true;
  }

  if(m61_text::display_owned()) {
      // Скрипт, напечатавший собственный интерфейс, владеет кадровым буфером до
      // завершения. Калькулятор продолжает работать, но его временные обновления
      // индикатора отбрасываются; обработчики ловушек публикуют выбранные кадры
      // через print.
      m61_display_was_owned = true;
      calculator_display_dirty = false;
      return;
  }
  if(m61_display_was_owned) {
      m61_display_was_owned = false;
      display_text[0] = (char) -1;
      calculator_display_dirty = true;
  }

  if(!calculator_display_dirty) return;
  if(core_61::is_RUN() && library_mk61::speed_is_max()) {
      const t_time_ms now = millis();
      if(!runtime_safety::time_reached(now, maximum_next_lcd_update)) return;
      maximum_next_lcd_update = now + cfg::MAXIMUM_LCD_UPDATE_MS;
  }

  calculator_display_dirty = false;
  if(!lcd_hooked) mk61_display_refresh();
}

inline void message_of_unuse(void) {
  // выдача трех сигналов
  for(int i=0; i<3; i++) {
    sound(PIN_BUZZER, 4000, 200, library_mk61::sound_volume());
    delay_with_sound_poll(250);
  }
}

void idle_signal_reset(void) {
  const t_time_ms now = millis();
  idle_signal_at = now + IDLE_SIGNAL_DELAY_MS;
#if defined(MK61_OLED1602_WS0010)
  // Keyboard and terminal input share this activity hook. Waking only changes
  // display-control; DDRAM/CGRAM and the current viewport remain intact.
  main_lcd().noteDisplayActivity(now);
#endif
}

void idle_signal_poll(void) {
  const t_time_ms now = millis();
  if(idle_signal_at == 0) {
    idle_signal_at = now + IDLE_SIGNAL_DELAY_MS;
    return;
  }
  if(!runtime_safety::time_reached(now, idle_signal_at)) return;

  idle_signal_at = now + IDLE_SIGNAL_DELAY_MS;
  // в режиме счета по программе выдачи звукового оповещения не производится
  if(core_61::is_CALC() && library_mk61::idle_signal_is_on()) message_of_unuse();
}

// ***********************************************************************************************
// *******************************   ЦИКЛ РАБОТЫ ОС mk61s ****************************************
// ***********************************************************************************************
void   mk61_baseloop_hook(i32 key);
void   mk61_menu_hook(i32 key);

using HookFunc = void (*)(i32 key);
static HookFunc input_focus = &mk61_baseloop_hook;
static bool user_short_press_pending = false;
static void leave_menu_mode(void) {
  user_short_press_pending = false;
  lcd_std_display_redraw();
  input_focus = &mk61_baseloop_hook;
}

void   mk61_menu_hook(i32 key) {
    if(key >= 0) {
      #if MK61_USER_EXPLORER_SHORTCUT
      if(key == KEY_USER_PRESS) {
        kbd::get_key(); // очистим буфер клавиатуры от этого кода
        kbd::handoff(kbd::Event(key));
        lcd_ru::restore_default_font();
        if(program_store_explorer_select() == action::MENU_EXIT) {
          leave_menu_mode();
          dbgln(MENU, "menu quit");
        } else {
          mk61_menu.select(-1);
        }
        return;
      }
      #endif

      const i32 result = mk61_menu.select(kbd::get_key());
      if( result < 0) {
        leave_menu_mode();
        dbgln(MENU, "menu quit");
      }
    }
}

// M61 обслуживает системные клавиши независимо от текущего фокуса ввода и от
// того, держит ли trap-обработчик сохранённый контекст во время `wait`.
// Р/Г/ГРД меняют внешний переключатель калькулятора, ESC отменяет сценарий и
// останавливает вычисление; привязанный OK ждёт завершения кадра. Остальные
// события во время сохранённого кадра
// снимаются из FIFO: передать их в замороженный снимок безопасно нельзя, а
// оставлять в голове очереди нельзя — они заслонят последующее управление.
static void service_m61_controls(void) {
  static bool was_active = false;
  if(!m61_text::active()) {
    was_active = false;
    kbd::clear_immediate_presses();
    return;
  }
  if(!was_active) {
    was_active = true;
    kbd::clear_immediate_presses();
  }
  if(!m61_text::keyboard_available()) return;
  const bool foreground = input_focus == &mk61_baseloop_hook &&
      !core_61::edit_program;
  // Unbound system keys retain their immediate path. Bound ones must reach
  // the same debounced DOWN/UP stream, before any native action is taken.
  if(!(foreground && m61_text::captures_key(m61_keys::ESC)) &&
     kbd::take_immediate_press(KEY_ESC)) {
    m61_text::cancel();
    if(core_61::is_RUN()) hidden_press_key(sw::RUN);
    kbd::handoff(kbd::Event(KEY_ESC_PRESS));
    was_active = false;
    lcd_std_display_redraw();
    return;
  }
  const i32 angle_keys[] = {KEY_DEGREE, KEY_GRADE, KEY_RADIAN};
  for(i32 key : angle_keys) {
    const i32 logical = m61_keys::logical_key(keyboard_layout::ACTIVE, key);
    if(!(foreground && m61_text::captures_key((u8)logical)) &&
       kbd::take_immediate_press(key)) (void)select_m61_angle_unit(key);
  }
  while(true) {
    const kbd::Event event(kbd::last_key());
    if(!event.valid()) return;
    const i32 keycode = event.key();
    const i32 logical = m61_keys::logical_key(keyboard_layout::ACTIVE, keycode);
    if(foreground && logical >= 0 &&
       m61_text::handle_key_event((u8)logical, event.press())) {
      (void)kbd::get_key();
      if(event.press()) (void)kbd::take_immediate_press(keycode);
      if(m61_text::calculator_suspended()) classic_timer::synchronize(false);
      continue;
    }
    if(keycode == KEY_DEGREE || keycode == KEY_GRADE || keycode == KEY_RADIAN) {
      (void)kbd::get_key();
      if(event.press()) (void)select_m61_angle_unit(keycode);
      continue;
    }
    if(keycode == KEY_ESC) {
      (void)kbd::get_key();
      if(event.release()) continue;
      m61_text::cancel();
      if(core_61::is_RUN()) hidden_press_key(sw::RUN);
      kbd::handoff(event);
      was_active = false;
      lcd_std_display_redraw();
      return;
    }
    if(!m61_text::calculator_suspended()) return;
    (void)kbd::get_key();
  }
}

void   mk61_baseloop_hook(i32 key) {
  // Обработчик ловушки владеет точным снимком калькулятора. Шаги и передачу
  // клавиш калькулятору нужно приостановить, пока `ret` не восстановит снимок.
  if(m61_text::calculator_suspended()) return;

  #if MK61_USER_EXPLORER_SHORTCUT
  if(key == KEY_USER_PRESS && !core_61::edit_program) {
    kbd::get_key(); // сервисная клавиша, не передаем ее в автомат МК-61
    user_short_press_pending = true;
    return;
  }
  #endif

  switch(key) {
    case  KEY_USER_RELEASE:
      kbd::get_key(); // очистим буфер клавиатуры от этого кода
        if(core_61::edit_program) {
          const isize mk61_IP = core_61::get_IP();
          dbgln(MENU, "release [USER], insert NOP to MK61 program in step ", mk61_IP);
          insert_cmd_in_program(mk61_IP, MK61_NOP);
          //disassembler.enable(); //cache_IP_mk61 = MK61_ip + 1; 
          //lcd_std_display_redraw();
        #if MK61_USER_EXPLORER_SHORTCUT
        } else if(user_short_press_pending) {
          user_short_press_pending = false;
          release_segment_ws_graphics();
          program_store_explorer_select();
          lcd_std_display_redraw();
        #endif
        }
      break;
    case  KEY_ESC_PRESS:
        kbd::get_key(); // очистим буфер клавиатуры от этого кода
        kbd::handoff(kbd::Event(key));
        release_segment_ws_graphics();
        input_focus = &mk61_menu_hook;
        mk61_menu.select(-1);  // Отобразим меню
      break;
    case  KEY_LOAD:
        kbd::get_key(); // очистим буфер клавиатуры от этого кода
        kbd::handoff(kbd::Event(key));
        release_segment_ws_graphics();
        if(Load() && !m61_text::active()) message_and_waitkey(library_mk61::text(" press any key! ", "   OK/KEY     "));
        lcd_std_display_redraw(); 
      break;
    case  KEY_SAVE:
        kbd::get_key(); // очистим буфер клавиатуры от этого кода
        kbd::handoff(kbd::Event(key));
        release_segment_ws_graphics();
        if(Store()) message_and_waitkey(library_mk61::text(" press any key! ", "   OK/KEY     "));
        lcd_std_display_redraw(); 
      break;
    case  KEY_RUN_PRESS:
        if(auto_start.pending()) { // Прерываем автостарт с расширенным кодом команды
          kbd::get_key(); // очистим буфер клавиатуры от этого кода
          auto_start.clear();
          return_auto_mode();
        }
      /*!!!без брейка так задумано!!!!*/
      [[fallthrough]];
    default:
      if(core_61::is_CALC()) { // Режим автоматической работы CALC без задержки!
        const u32 now = millis();
        monitor_switch_angle_unit(now); // Слежение за положением и сохранение во флеш-памяти переключателя градусной меры (только в режиме АВТ)

        if(ext_command.code != 0) { // Запуск расширенной программы МК-61s, после выполненого С/П
          const u8 command_code = ext_command.code;
          ext_command.code = 0;
          t_time_ms delay_ms = 0;

          if(!runtime_safety::valid_extended_command(command_code, COUNT_EXT_COMMAND) ||
             !runtime_safety::extended_command_delay(command_code, delay_ms)) {
            dbgln(EXT_RUN, "Rejected extended code = ", command_code);
            return_auto_mode();
          } else {
            dbgln(EXT_RUN, "AUTO START ENABLE! Extended code = ", command_code);
            switch(command_code) {
            case  ext_run_stop::WAIT_02:
            case  ext_run_stop::WAIT_05:
            case  ext_run_stop::WAIT_1:
            case  ext_run_stop::WAIT_2:
              break;
            case  ext_run_stop::WR_R10: // Записать X в R10
                core_61::get_stack_register(stack::X, ext61_reg[0]);
              break;
            case  ext_run_stop::RD_R10: // Прочитать R10 в X
                core_61::set_stack_register(stack::X, &ext61_reg[0]);
              break;
            default:
              break;
            }
            auto_start.schedule(ext_command.time, delay_ms);
          }
        }

        if(auto_start.due(now) && kbd::push((i8) KEY_RUN_PRESS)) { // Повторный пуск С/П
           auto_start.clear();
           dbgln(EXT_RUN, "START program by time (auto start)...");
        }

        mk61_process();
      } else {        // В режиме СЧЁТ CLASSIC использует таймер, MAXIMUM идёт пакетами без задержки.
        if(!library_mk61::speed_is_classic() || classic_timer::take_step()) {
          mk61_process();
        }
      }
  }
}

#ifdef TERMINAL
static bool terminal_service_in_progress;

static bool terminal_poll_due(void) {
  static u8 maximum_serial_poll_divider;
  const bool maximum_run = core_61::is_RUN() && library_mk61::speed_is_max();
  if(!maximum_run) {
    maximum_serial_poll_divider = 0;
    return true;
  }
  const bool due = maximum_serial_poll_divider == 0;
  maximum_serial_poll_divider++;
  if(maximum_serial_poll_divider >= cfg::MAXIMUM_SERIAL_POLL_LOOPS) {
    maximum_serial_poll_divider = 0;
  }
  return due;
}

// Терминальный ввод обслуживается из idle_main_process(), а не только из
// внешнего цикла. Это позволяет desktop-клиенту запустить USB-экран, пока
// дисплеем владеет блокирующий редактор переднего плана, и сохраняет работу
// терминальных команд `kbd` после подключения. За один холостой цикл
// обрабатывается одна полная команда.
static void service_terminal(void) {
  if(terminal_service_in_progress || usb_mass_storage::active() ||
     usb_screen::wireBusy() ||
     !terminal_poll_due()) return;

  terminal_service_in_progress = true;
#if MK61_ENABLE_USB_SCREEN
  if(usb_screen::active()) {
    u8 terminal_byte = 0;
    while(usb_screen::takeTerminalByte(terminal_byte)) {
      const class_terminal::InputResult result =
        terminal.input_handler(terminal_byte);
      if(result.key >= 0) kbd::push((i8) result.key);
      if(result.line_complete) break;
    }
  } else
#endif
  {
    const i32 key_from_terminal = terminal.serial_input_handler();
    if(key_from_terminal >= 0) kbd::push((i8) key_from_terminal);
  }
  terminal_service_in_progress = false;
}
#endif

#if MK61_IDLE_WFI_SUPPORTED
static bool top_level_idle_sleep_permitted;
static u8 idle_main_depth;

static bool idle_periodic_wake_ready(void) {
  const u32 required = SysTick_CTRL_ENABLE_Msk | SysTick_CTRL_TICKINT_Msk;
  return (SysTick->CTRL & required) == required;
}

static bool idle_terminal_work_pending(void) {
#ifdef TERMINAL
  // DTR only means that a host has the CDC endpoint open. Shallow WFI keeps
  // USB configured and the USB/SysTick interrupt wakes us for actual input.
  return terminal_service_in_progress || Serial.available() > 0;
#else
  return false;
#endif
}

static idle_sleep_policy::Conditions idle_sleep_conditions(void) {
  MK61_IDLE_PROFILE_SCOPE(IDLE_SLEEP_CONDITIONS);
  const classic_scheduler::Snapshot classic = classic_timer::statistics();
  const bool calculator_idle =
      input_focus == &mk61_baseloop_hook &&
      core_61::is_CALC() &&
      !core_61::edit_program &&
      !lcd_hooked &&
      !m61_text::active() &&
      !m61_text::calculator_suspended() &&
      !user_short_press_pending &&
      !kbd::handoff_pending() &&
      mk61_calculator_is_idle();
  const idle_sleep_policy::Conditions result = {
    top_level_idle_sleep_permitted && idle_main_depth == 1,
    calculator_idle,
    usb_mass_storage::active(),
    usb_screen::idleWorkPending(),
    idle_terminal_work_pending(),
    sound_busy(),
    kbd::last_key() >= 0 || kbd::any_key_pressed(),
    classic.active || classic.pending != 0,
    auto_start.pending() || angle_save.pending() ||
        user_short_press_pending || kbd::handoff_pending(),
    idle_periodic_wake_ready()
  };
  return result;
}

#if MK61_DEEP_IDLE_SUPPORTED
static deep_idle_policy::Conditions deep_idle_conditions(
    const idle_sleep_policy::Conditions& light) {
  const spi1_arbiter::Snapshot spi1 = spi1_bus::statistics();
  rtc_clock::StartupSnapshot rtc = {};
#if MK61_USB_SUSPEND_SUPPORTED
  const bool msc_quiescent = usb_mass_storage::deep_idle_quiescent();
  const bool usb_stop_ready =
      usb_power::stop_blockers(msc_quiescent, millis()) == 0U;
  const bool msc_blocked = light.usb_mass_storage_active && !msc_quiescent;
#else
  const bool usb_stop_ready = true;
  const bool msc_blocked = light.usb_mass_storage_active;
#endif
  return {
    light.foreground_context,
    light.calculator_idle,
    msc_blocked,
    usb_screen::active(),
    light.terminal_work_pending,
    light.sound_active,
    light.keyboard_active,
    light.classic_active,
    light.scheduled_work,
    spi1.state == spi1_arbiter::State::IDLE,
    main_lcd().deepIdleReady(),
    rtc_clock::startup_snapshot(rtc),
    independent_watchdog::running(),
    false,
    usb_stop_ready
  };
}
#endif
#endif

void  loop() {
  mpu_guard::observe_stack();
  static u32 top_level_display_mode_revision =
    main_lcd().displayModeRevision();
  #if MK61_IDLE_WFI_SUPPORTED
  top_level_idle_sleep_permitted = true;
  #endif
  idle_main_process();
  #if MK61_IDLE_WFI_SUPPORTED
  top_level_idle_sleep_permitted = false;
  #endif

  // CLASSIC считается только в основном контексте калькулятора. Меню,
  // trap-снимок и фильтр выхода из меню останавливают таймер и сбрасывают его
  // фазу, как прежде останавливали продвижение loop-счётчика.
  classic_timer::synchronize(
      input_focus == &mk61_baseloop_hook &&
      core_61::is_RUN() &&
      library_mk61::speed_is_classic() &&
      !m61_text::calculator_suspended() &&
      !kbd::handoff_pending());

  u32 crash_runtime_state = crash_dump::RUNTIME_CALCULATOR;
  if(usb_mass_storage::active()) {
    crash_runtime_state = crash_dump::RUNTIME_USB_MASS_STORAGE;
  } else if(usb_screen::active()) {
    crash_runtime_state = crash_dump::RUNTIME_USB_SCREEN;
  } else if(m61_text::active()) {
    crash_runtime_state = crash_dump::RUNTIME_M61;
  } else if(input_focus == &mk61_menu_hook) {
    crash_runtime_state = crash_dump::RUNTIME_MENU;
  } else if(core_61::is_RUN()) {
    crash_runtime_state = library_mk61::speed_is_classic()
        ? crash_dump::RUNTIME_RUN_CLASSIC
        : crash_dump::RUNTIME_RUN_FAST;
  }
  const u32 crash_now = millis();
  const u32 crash_detail = ((u32) core_61::get_IP() & 0xFFFFU) |
      (core_61::edit_program ? (1UL << 16) : 0U) |
      (m61_text::calculator_suspended() ? (1UL << 17) : 0U) |
      (lcd_hooked ? (1UL << 18) : 0U);
  crash_dump::update_runtime(
      crash_runtime_state, crash_detail, crash_now);
  static u32 next_crash_timer_snapshot;
  if(next_crash_timer_snapshot == 0 ||
     runtime_safety::time_reached(crash_now, next_crash_timer_snapshot)) {
    next_crash_timer_snapshot = crash_now + 1000U;
    const classic_scheduler::Snapshot classic = classic_timer::statistics();
    crash_dump::update_classic(
        classic.ticks, classic.steps, classic.missed_ticks, classic.pending);
  }
  const u32 next_display_mode_revision = main_lcd().displayModeRevision();
  if(next_display_mode_revision != top_level_display_mode_revision) {
    top_level_display_mode_revision = next_display_mode_revision;
#if defined(MK61_DISPLAY_LCD1602) && MK61_ENABLE_USB_SCREEN
    core_61::set_plot_size(main_lcd().usbScreenActive() ? mk61_plot::CLASSIC :
        (MK61_WS0010_GRAPHICS_100X16 ? mk61_plot::OLED : mk61_plot::CGRAM));
#endif
    // Главное меню работает неблокирующим hook-обработчиком и потому не
    // проходит через class_menu::wait_key(), где модальные меню замечают смену
    // поверхности. Без явной перерисовки USB Screen сначала показывает
    // унаследованный двухстрочный снимок LCD1602 до первого нажатия.
    if(input_focus == &mk61_menu_hook) {
      mk61_menu.select(-1);
    } else if(input_focus == &mk61_baseloop_hook && !lcd_hooked &&
       !m61_text::active() && !user_short_press_pending) {
      lcd_std_display_redraw();
    }
  }

  // Двоичный пакет USB-экрана может занимать несколько записей CDC. Службы с
  // последовательным выводом приостанавливаются между его частями, а обработка
  // калькулятора и клавиш продолжается. Текст терминала выводится только между
  // полными пакетами в кадрах.
  const bool usb_screen_wire_busy = usb_screen::wireBusy();

  // `wait` в trap-обработчике не продвигает автомат калькулятора, поэтому
  // дополнительно опрашиваем матрицу из системного цикла. Работающий
  // калькулятор получает все клавиши; замороженный trap — только управление
  // M61. Сам сканер ограничивает частоту до безопасного периода сигнала.
  if(m61_text::active()) {
    scan_m61_runtime_keyboard();
  }
  if(!usb_screen_wire_busy) m61_text::service();
  service_m61_controls();
  if(input_focus == &mk61_baseloop_hook && !usb_screen_wire_busy &&
     !usb_mass_storage::active() && !lcd_hooked && program_store_explorer_resume())
    lcd_std_display_redraw();

  const i32 used_key = kbd::last_key();

#if defined(MK61_OLED1602_WS0010) && MK61_WS0010_GRAPHICS_100X16
  if(used_key >= 0 && main_lcd().ws0010GraphicsQualificationActive()) {
    // A qualification pattern is deliberately modal.  Consume the complete
    // press/release pair, restore character RAM/font atomically and do not let
    // the same key also act on the calculator or menu behind the test.
    const bool restored = main_lcd().endWs0010Graphics();
    (void) kbd::get_key();
    kbd::handoff(kbd::Event(used_key));
    if(restored) {
      lcd_ru::restore_default_font();
      lcd_std_display_redraw();
    }
    kbd::scan();
    return;
  }
#endif

  if(used_key >= 0) { 
  //== кнопка нажата - перепланировка выдачи сообщения о бездействии на следующие 5 минут
    rtc_idle_clock::hide(main_lcd());
    idle_signal_reset();
    library_mk61::defer_settings_state_save();
  } else { 
    if(input_focus == &mk61_baseloop_hook) library_mk61::poll_settings_state_save();
  }

  // Перехват клавиатуры программным модулем
  input_focus(used_key);
  kbd::scan();

  const bool calculator_context =
      input_focus == &mk61_baseloop_hook &&
      core_61::is_CALC() &&
      !core_61::edit_program &&
      !lcd_hooked &&
      !m61_text::active() &&
      !user_short_press_pending &&
      !kbd::handoff_pending();
  const bool calculator_idle =
      calculator_context &&
      mk61_calculator_is_idle() &&
      !MnemoLabel.command_input_pending() &&
      kbd::last_key() < 0 &&
      !kbd::any_key_pressed();
  rtc_idle_clock::poll(main_lcd(), calculator_context, calculator_idle);
}

// May run inside an unpublished C9 transaction with pinned temporaries.
// Only sample/enqueue input and transport USB control packets here.
void storage_io_process(void) {
  if(__get_IPSR()!=0 ||
     (!language_vm::storage_input_active() && !m61_text::loading_program()))return;
  kbd::scan_during_storage();
  usb_screen::service_during_storage();
}

void idle_main_process(void) {
  compute_clock::poll(millis());
  #if MK61_IDLE_WFI_SUPPORTED
  idle_main_depth++;
  #endif
  MK61_PROFILE_SCOPE(dwt_profiler::Point::IDLE_MAIN);
  { MK61_IDLE_PROFILE_SCOPE(IDLE_POWER); power_monitor::poll(millis()); }
  { MK61_IDLE_PROFILE_SCOPE(IDLE_RTC); rtc_clock::poll(); }
  { MK61_IDLE_PROFILE_SCOPE(IDLE_MSC); usb_mass_storage::service(); }
  usb_screen::service();
#if MK61_USB_POWER_OBSERVER_SUPPORTED
  { MK61_IDLE_PROFILE_SCOPE(IDLE_USB_POWER); usb_power::service(millis()); }
#endif
  // Уведомление принимается здесь, но нельзя считать, что передним планом
  // владеет калькулятор. Активный редактор или меню перерисуется при смене
  // ревизии режима дисплея, а внешний цикл обработает калькулятор после выхода
  // из вложенного интерфейса.
  (void) usb_screen::takeEvent();
  #ifdef TERMINAL
  { MK61_IDLE_PROFILE_SCOPE(IDLE_TERMINAL); service_terminal(); }
  #endif
  {
  MK61_IDLE_PROFILE_SCOPE(IDLE_SOUND);
  if(!sound_busy()) {
    rtc_clock::AlarmEvent alarm_event = {};
    if(rtc_clock::take_alarm_event(alarm_event)) {
      // Alarm is notification-only: never seize the display or auto-run a
      // program. The user's normal volume setting, including mute, applies.
      sound(PIN_BUZZER, alarm_event.missed ? 1600 : 2400, 250,
            library_mk61::sound_volume());
    }
  }
  sound_poll();
  }
  { MK61_IDLE_PROFILE_SCOPE(IDLE_LED); led::control(); }
  { MK61_IDLE_PROFILE_SCOPE(IDLE_DISK); disk_activity::poll(); }
  { MK61_IDLE_PROFILE_SCOPE(IDLE_FLUSH); main_lcd().flush(); }
#if defined(MK61_OLED1602_WS0010)
  {
  MK61_IDLE_PROFILE_SCOPE(IDLE_OLED);
  bool passive_calculator_wait =
      input_focus == &mk61_baseloop_hook &&
      core_61::is_CALC() &&
      !core_61::edit_program &&
      !lcd_hooked &&
      !m61_text::active() &&
      !m61_text::calculator_suspended() &&
      !user_short_press_pending &&
      !kbd::handoff_pending() &&
      mk61_calculator_is_idle() &&
      !kbd::any_key_pressed();
  #if MK61_IDLE_WFI_SUPPORTED
  // A modal program calls idle_main_process() recursively.  Its calculator
  // state may happen to look idle, so only the real top-level calculator wait
  // is eligible for the OLED inactivity timeout.
  passive_calculator_wait = passive_calculator_wait &&
      top_level_idle_sleep_permitted && idle_main_depth == 1;
  #endif
  main_lcd().pollOledProtection(millis(), passive_calculator_wait);
  }
#endif
  { MK61_IDLE_PROFILE_SCOPE(IDLE_SIGNAL); idle_signal_poll(); }
  // Единственная production reload-точка IWDG: все foreground-сервисы этого
  // epoch уже вернулись. Зависание внутри любого из них не дойдёт сюда.
  { MK61_IDLE_PROFILE_SCOPE(IDLE_WATCHDOG); independent_watchdog::foreground_epoch(millis()); }
  #if MK61_IDLE_WFI_SUPPORTED
  #if MK61_DEEP_IDLE_SUPPORTED
  if(deep_idle::service_needed()) {
    MK61_IDLE_PROFILE_SCOPE(IDLE_DEEP);
    const idle_sleep_policy::Conditions light = idle_sleep_conditions();
    (void) deep_idle::service(deep_idle_conditions(light), millis());
  }
  #endif
  // Nested/modal services still poll every peripheral above. WFI can only
  // belong to the top-level epoch, so do not build its expensive snapshot or
  // count impossible attempts while a VM/editor owns the foreground.
  if(top_level_idle_sleep_permitted && idle_main_depth == 1) {
    (void) idle_sleep::attempt(idle_sleep_conditions());
  }
  idle_main_depth--;
  #endif
}

void event_hold_key(i32 holded_key, i32 hold_quant) {
  const i32 logical = m61_keys::logical_key(keyboard_layout::ACTIVE, holded_key);
  if(holded_key != KEY_CX && logical >= 0 &&
     m61_text::captures_key((u8)logical)) return;
  switch(holded_key) {
      case KEY_CX:
          if(hold_quant == 0) {
            const bool key_script = m61_text::key_bindings_active();
            const bool handlers_cleared =
                m61_text::clear_bindings_and_traps();
            if(key_script) {
              m61_text::cancel();
              if(core_61::is_RUN()) hidden_press_key(sw::RUN);
            }
            const bool display_restored =
                core_61::restore_standard_display();
            dbgln(MINI, "HOLD [Cx]: handlers=", handlers_cleared,
                  " display=", display_restored);
            lcd_std_display_redraw();
          }
          // Длинное Cx — одноразовое действие. Короткое нажатие уже было
          // передано калькулятору обычным путём; удержание дополнительно
          // снимает bind/trap и выходит из префиксного режима экрана.
          kbd::clear_hold_key();
        break;
      case KEY_USER_PRESS: // Удержание клавиши USER, вывод стека XYZT на экран
          #if MK61_USER_EXPLORER_SHORTCUT
          user_short_press_pending = false;
          #endif
          lcd_hooked = true;  // перехват экрана
          dbgln(MENU, "HOLD [USER], quant = ", hold_quant);
          lcd_stack_output();
        break;
      default:
        kbd::clear_hold_key();
  }
}

void event_unhold_key(i32 unholded_key, i32 hold_quant) {
  const i32 logical = m61_keys::logical_key(keyboard_layout::ACTIVE, unholded_key);
  if(logical >= 0 && m61_text::captures_key((u8)logical)) return;
  switch(unholded_key) {
      case KEY_USER_PRESS:
          #if MK61_USER_EXPLORER_SHORTCUT
          user_short_press_pending = false;
          #endif
          lcd_hooked = false;
          dbgln(MENU, "UNHOLD [USER], quant = ", hold_quant);
          // The release belongs to this gesture; neighboring FIFO input stays.
          kbd::handoff(kbd::Event(KEY_USER_PRESS));
          lcd_std_display_redraw();
        break;
  }
}
