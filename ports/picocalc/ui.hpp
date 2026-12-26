#ifndef MK61_PICOCALC_UI_HPP
#define MK61_PICOCALC_UI_HPP
#include "calculator.hpp"
#include "settings.hpp"
#include "clock.hpp"
#include "calculator_input.hpp"

namespace picocalc {
enum class Page : u8 { CALCULATOR, MAIN, SETTINGS, FONTS, SYSTEM, INFO, HARDWARE, NOTICE, CONFIRM, CLOCK, ALARMS };
enum class Action : u8 { NONE, RESTART, BOOTLOADER, RESET, USB_DISK, EXPLORER, DEVELOPMENT, FORMAT, USB_SCREEN, SLEEP };
enum class View : u8 { STACK, REGISTERS, PROGRAM, HELP };

class Ui {
public:
    static constexpr unsigned MENU_COLUMNS=3, SETTINGS_ROWS=8;
    static constexpr unsigned REGISTER_COUNT=15, REGISTER_ROWS=6, REGISTER_COLUMNS=2;
    static constexpr unsigned VISIBLE_REGISTERS=REGISTER_ROWS*REGISTER_COLUMNS;
    void init(const Settings& value = Settings{});
    bool input(u8 code, Calculator& calculator);
    bool manual_input(u8 code, Calculator& calculator) { return calculator_input_.input(code,calculator,settings_.keyboard_mode!=0); }
    bool finish_input(Calculator& calculator) { return calculator_input_.finish(calculator); }
    const CalculatorInput& calculator_input() const { return calculator_input_; }
    Page page() const { return page_; }
    bool bootloader_confirmation() const { return page_==Page::CONFIRM && confirm_==Action::BOOTLOADER; }
    View view() const { return view_; }
    u8 offset() const { return offset_; }
    u8 selected() const { return selected_[(unsigned)page_]; }
    unsigned count() const;
    unsigned first_setting() const;
    const char* setting_label(unsigned index) const;
    void setting_value(unsigned index,char out[32]) const;
    const Settings& settings() const { return settings_; }
    bool apply_settings(const Settings& value,bool persist=true);
    u32 settings_revision() const { return settings_revision_; }
    const char* title() const;
    void row(unsigned index, char out[64]) const;
    const char* footer() const;
    const char* page_name() const;
    Action take_action();
    void calculator_page() { page_ = Page::CALCULATOR; }
    void program_view() { page_=Page::CALCULATOR;view_=view_==View::PROGRAM?View::STACK:View::PROGRAM;offset_=0; }
    void sync_alarms();
private:
    const char* text(const char* en, const char* ru) const { return settings_.russian ? ru : en; }
    void notice(Page parent, const char* en, const char* ru);
    void adjust(int direction, Calculator& calculator, bool cycle);
    Settings settings_;
    CalculatorInput calculator_input_;
    Page page_ = Page::CALCULATOR, parent_ = Page::MAIN;
    View view_ = View::STACK;
    Action action_ = Action::NONE, confirm_ = Action::NONE;
    u8 selected_[11] = {};
    clock::DateTime clock_edit_;
    clock::Alarm alarm_edit_;
    u8 alarm_index_=0;
    u8 offset_ = 0;
    u32 settings_revision_ = 0;
    const char* notice_en_ = "", *notice_ru_ = "";
};
} // namespace picocalc
#endif
