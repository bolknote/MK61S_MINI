#include "mk61emu_core.h"

#include "crc32.hpp"
#include "m61_text.hpp"
#include "mk61_ref.hpp"
#include "mk8_literal.hpp"
#include "program_load.hpp"
#include "screen.hpp"
#include "script.hpp"
#include "clock.hpp"
#include "services.hpp"
#include "terminal_catalog.hpp"
#include "terminal_mnemonics.hpp"
#include "terminal_script.hpp"
#include "zx0.hpp"
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace picocalc;
void source(const char *path, const char *text) {
  assert(files::write_text(path, text, (unsigned)std::strlen(text)));
}
void asset(const char *from, const char *to) {
  std::ifstream input(from, std::ios::binary);
  assert(input.good());
  const std::string bytes((std::istreambuf_iterator<char>(input)), {});
  assert(files::write(to, (const u8 *)bytes.data(), (unsigned)bytes.size()));
}
void tick(Calculator &calc) {
  m61_text::service();
  if (!m61_text::calculator_suspended())
    calc.tick();
  m61_text::service();
}
double reg(unsigned index) {
  double value = 0;
  assert(mk61_ref::read({mk61_ref::Kind::R, (u8)index}, value));
  return value;
}
double x() {
  double value = 0;
  assert(mk61_ref::read({mk61_ref::Kind::X, 0}, value));
  return value;
}
template <typename Predicate> void until(Calculator &calc, Predicate done) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!done() && std::chrono::steady_clock::now() < deadline) {
    tick(calc);
    if (m61_text::calculator_suspended())
      std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  m61_text::Error error{};
  if (m61_text::last_error(error))
    std::fprintf(stderr, "M61 test %s:%u %s\n", error.script, error.line,
                 error.message);
  if (!done())
    std::fprintf(
        stderr,
        "M61 timeout: active=%d suspended=%d RUN=%d IP=%u X=%g R3=%g R4=%g\n",
        m61_text::active(), m61_text::calculator_suspended(), core_61::is_RUN(),
        core_61::get_IP(), x(), reg(3), reg(4));
  assert(done() && !m61_text::last_error(error));
}
void reset(Calculator &calc, Services &services) {
  m61_text::cancel();
  calc.init();
  script::attach(calc, services);
  script::memory_mode(2);
  services.open(Action::DEVELOPMENT, false, calc);
  services.input(0x1B);
  services.set_pump(nullptr, nullptr);
}
} // namespace
void picocalc_m61_test() {
  using namespace picocalc;
  Calculator calc;
  static Services services;
  assert(files::mkdir("/M61 Tests") && files::mkdir("/M61 Tests/lib"));
  for (unsigned id = 0; id < 256; ++id)
    assert(terminal_command_allowed_in_script((u8)id) ==
           terminal_script::command_supported((u8)id));
  assert(terminal_script::execute("date 2026-10-17 18:00:00").kind==terminal_protocol::ResultKind::OK);
  assert(picocalc::clock::configured());
  assert(terminal_script::execute("alarm a in 10").kind==terminal_protocol::ResultKind::OK);
  assert(terminal_script::execute("date 2026-10-17 18:00:00",true).kind==terminal_protocol::ResultKind::ERROR);
  assert(terminal_script::execute("alarm a off").kind==terminal_protocol::ResultKind::OK);

  reset(calc, services);
  source("/M61 Tests/lib/child.m61", "R0= 8\nret\n");
  source("/M61 Tests/lib/a.tbi", "10 A=7\n20 @(3)=11\n30 END\n");
  source("/M61 Tests/lib/b.tbi", "10 .R1=A+@(3)\n20 END\n");
  source("/M61 Tests/lib/f1.foc", "1.10 SET A=3; EXIT\n");
  source("/M61 Tests/lib/f2.foc", "1.10 SET .R2=A+1; EXIT\n");
  source("/M61 Tests/main.m61",
         "R0= 6\nopen lib/child.m61\nopen lib/a.tbi\nopen lib/f1.foc\nopen "
         "lib/b.tbi\nopen lib/f2.foc\nif r1==18 run :ok\nR3= -1\nret\n:ok\nR3= "
         "42\nret\n");
  services.open(Action::EXPLORER, false, calc);
  assert(services.input('/'));
  for (const char *p = "M61 Tests/main.m61"; *p; ++p)
    assert(services.input((u8)*p));
  assert(services.input('\n') &&
         std::strcmp(services.page_name(), "EDITOR") == 0 &&
         std::strcmp(services.path(), "/M61 Tests/main.m61") == 0);
  services.input(0x1B);
  services.input(0x1B);
  assert(script::start("/M61 Tests/main.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(reg(0) == 8 && reg(1) == 18 && reg(2) == 4 && reg(3) == 42);

  // A helper replaces the source buffer while it runs. Unsaved root text
  // must return to its editor with the cursor/dirty state intact.
  const char *unsaved = "open \"M61 Tests/lib/a.tbi\"\nR8= 43\nret\n";
  services.new_document(Document::MK61);
  for (const char *p = unsaved; *p; ++p)
    assert(services.input((u8)*p));
  assert(services.input(0x83));
  services.tick();
  assert(!m61_text::active() && services.dirty() &&
         std::strcmp(services.page_name(), "EDITOR") == 0 &&
         !services.path()[0] &&
         services.source_size() == std::strlen(unsaved) && reg(8) == 43);
  char restored[Services::COLS + 1];
  services.row(0, restored);
  assert(std::strstr(restored, "M61 Tests/lib/a.tbi"));

  reset(calc, services);
  source("/M61 Tests/run.m61", "hin 0000 010E021050\nrun\nR4= 17\nret\n");
  assert(script::start("/M61 Tests/run.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(x() == 3 && reg(4) == 17);

  // The hidden RUN key can execute the first instruction before returning.
  reset(calc, services);
  source("/M61 Tests/stop.m61", "hin 0000 50\nrun\nR4= 17\nret\n");
  assert(script::start("/M61 Tests/stop.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(reg(4) == 17);

  // Load the shipped calculator program from FAT. Both screens retain the
  // calculator status area and use the indicator for the graph.
  reset(calc, services);
  asset("programs/examples/Parabola.m61", "/M61 Tests/Parabola.m61");
  assert(script::start("/M61 Tests/Parabola.m61"));
  until(calc, [] { return !m61_text::active(); });
  {
    auto model = calc.snapshot();
    assert(!m61_text::display_owned() && !services.active());
    assert(model.plot.pixels && model.plot.size.width == 312 && model.plot.size.height == 35);
    for (unsigned col = 0; col < 312; ++col) {
      const double arg = -2.0 + 4.0 * col / 311;
      const unsigned row = (unsigned)((1.0 - arg * arg / 4.0) * 34 + 0.5);
      assert(model.plot.pixel(col, row));
    }
    Ui ui;
    ui.init(Settings{});
    Screen screen;
    screen.render(model, true, &ui, &services);
    u8 usb[1536];
    screen.logical_frame(ui, services, usb);
    assert((usb[3*192] & 16) && (usb[3*192+191] & 16) && (usb[7*192+95] & 8));
    std::vector<u8> before(screen.data(),screen.data()+Screen::BYTES);
    for(unsigned row=0; row<35; ++row) for(unsigned col=0; col<312; ++col)
      assert(screen.pixel(col+4,row+78)==model.plot.pixel(col,row));
    model.plot = {};
    model.plot_revision = 0;
    assert(screen.render(model,true,&ui,&services));
    for(unsigned row=0; row<320; ++row) if(row<78 || row>=113)
      assert(!std::memcmp(before.data()+row*Screen::STRIDE,
                          screen.data()+row*Screen::STRIDE, Screen::STRIDE));

    // PLOT(0.6, 0.48) lands on (1, 1). Rounding in logical coordinates
    // before scaling would yield (2, 0). USB must keep this isolated point.
    reset(calc, services);
    source("/M61 Tests/point.m61", "reinit\nhin 0000 000A060E000A04082F1050\nrun\n");
    assert(script::start("/M61 Tests/point.m61"));
    until(calc, [] { return !m61_text::active(); });
    model = calc.snapshot();
    assert(model.plot.pixels && model.plot.pixel(1,1) && !model.plot.pixel(2,0));
    assert(screen.render(model, true, &ui, &services));
    assert(screen.pixel(5,79) && !screen.pixel(6,78));
    screen.logical_frame(ui, services, usb);
    assert(usb[3*192+1] & (1 << 5));
  }

  for (const char *program : {"2F0C", "011F2F"}) {
    reset(calc, services);
    const auto text = std::string("hin 0000 ") + program + "\nrun\nR4= 17\nret\n";
    source("/M61 Tests/invalid.m61", text.c_str());
    script::start("/M61 Tests/invalid.m61");
    for (unsigned i = 0; i < 1000 && m61_text::active(); ++i)
      tick(calc);
    m61_text::Error error{};
    assert(!m61_text::active() && m61_text::last_error(error));
    assert(error.line == 2 && std::strcmp(error.message, "MK-61 extension error") == 0);
    assert(core_61::extended_program_error() && reg(4) == 0);
  }

  reset(calc, services);
  source(
      "/M61 Tests/trap.m61",
      "hin 0000 010E021050\ntrap 2 run :frame\nrun\nR3= 41\nret\n:frame\nprint "
      "off\nprint \"TRAP {X}\"\nwait 5\nprint on\nret\n");
  assert(script::start("/M61 Tests/trap.m61"));
  until(calc, [] {
    return m61_text::calculator_suspended() && m61_text::display_owned();
  });
  assert(core_61::owned_context_buffer(core_61::ContextBufferOwner::M61_TRAP));
  assert(script::input('a') && MK61Emu_GetAngleUnit() == RADIAN);
  until(calc, [] { return reg(3) == 41 && !core_61::is_RUN(); });
  assert(x() == 3 && MK61Emu_GetAngleUnit() == RADIAN && m61_text::active());
  assert(!core_61::owned_context_buffer(core_61::ContextBufferOwner::M61_TRAP));

  reset(calc, services);
  source("/M61 Tests/bind.m61", "bind 01 run :one\nret\n:one\nR0= 9\nret\n");
  assert(script::start("/M61 Tests/bind.m61") && m61_text::active());
  assert(calc.input('1'));
  until(calc, [] { return reg(0) == 9; });
  assert(x() == 0 && m61_text::active());

  // Physical bindings run against the real ROM at command boundaries, with
  // no C/P and no restarting the running program. Hold/release stay distinct.
  reset(calc, services);
  source("/M61 Tests/keys.m61",
         "bind key 04 down run :left\nbind key 04 up run :left_up\n"
         "bind key 06 down run :right\nbind key 06 up run :right_up\n"
         "bind key 15 down run :run_key\nbind key 14 down run :escape\n"
         "hin 0000 0D1A471F510000\nrun\nret\n"
         ":left\nR8= 1\nret\n:left_up\nR8= 0\nret\n"
         ":right\nR9= 1\nret\n:right_up\nR9= 0\nret\n"
         ":run_key\nRA= 55\nret\n:escape\nRB= 14\nret\n");
  assert(script::start("/M61 Tests/keys.m61"));
  until(calc, [] { return core_61::is_RUN() && reg(7)==90; });
  assert(script::input(KeyEvent{1,'4'}));
  until(calc, [] { return reg(8)==1; });
  assert(core_61::is_RUN());
  assert(script::input(KeyEvent{2,'4'})); // BIOS hold is not a second DOWN
  assert(script::input(KeyEvent{1,'6'}));
  until(calc, [] { return reg(9)==1; });
  assert(script::input(KeyEvent{3,'4'}));
  until(calc, [] { return reg(8)==0; });
  assert(reg(9)==1 && core_61::is_RUN());
  assert(script::input(KeyEvent{3,'6'}));
  until(calc, [] { return reg(9)==0; });
  // USB Screen supplies the native calculator scan independently of text.
  assert(script::input(KeyEvent{1,'?',keyboard_layout::MINI.digit[4]}));
  until(calc, [] { return reg(8)==1; });
  assert(script::input(KeyEvent{3,'?',keyboard_layout::MINI.digit[4]}));
  until(calc, [] { return reg(8)==0; });
  assert(script::input('r'));
  until(calc, [] { return reg(10)==55; });
  assert(core_61::is_RUN());
  assert(script::input(0x1B));
  until(calc, [] { return reg(11)==14; });
  assert(core_61::is_RUN() && m61_text::active());

  reset(calc, services);
  source("/M61 Tests/manual.md", "# Manual\n\nUse **OK**.\n");
  source("/M61 Tests/ok.m61",
         "bind key 13 down run :help\nret\n:help\nopen? manual.md\nret\n");
  unsigned viewer_keys = 0;
  services.set_pump(
      [](void *raw, u8 &key) {
        ++*(unsigned *)raw;
        key = 0x1B;
        return true;
      },
      &viewer_keys);
  assert(script::start("/M61 Tests/ok.m61") && script::input('\n'));
  until(calc, [&] { return viewer_keys && !m61_text::calculator_suspended(); });
  assert(m61_text::active());
  assert(script::input(0x1B) && !m61_text::active());

  reset(calc, services);
  asset("programs/games/Turochamp/Turochamp.FMK", "/M61 Tests/Turochamp.FMK");
  source("/M61 Tests/lib/font.tbi",
         "10 .R6=COLS\n20 .R7=ROWS\n30 PRINT \"FONT\"\n40 END\n");
  source("/M61 Tests/font.m61", "loadfont Turochamp\nopen lib/font.tbi\nbind "
                                "key 13 down run :key\nret\n:key\nret\n");
  assert(script::start("/M61 Tests/font.m61"));
  until(calc, [] { return reg(6) > 0; });
  assert(reg(6) == 27 && reg(7) == 9 && script::font_active());
  char row[65];
  script::text_row(0, row, sizeof(row));
  assert(std::strstr(row, "FONT"));
  // A completed BASIC part retains the full M61 display between parts.
  // Zero bits must erase the calculator header as well as its separator.
  assert(!services.active() && m61_text::display_owned());
  Ui display_ui;
  display_ui.init(Settings{});
  Screen retained;
  retained.render(calc.snapshot(), true, &display_ui, &services);
  const u8 *expected_native = script::native_frame();
  assert(expected_native);
  for (unsigned y = 0; y < 320; ++y)
    for (unsigned x = 0; x < 320; ++x)
      assert(retained.pixel(x, y) ==
             bool(expected_native[y / 8 * 320 + x] & (1U << (y % 8))));
  // Exercise every tile, orientation and zero overwrite with unrelated
  // canvases, rather than accepting only one text-shaped bitmap.
  std::vector<u8> noise(Screen::BYTES);
  u32 word=0x713519B3U;
  for(unsigned pass=0;pass<4;++pass) {
    for(auto& byte:noise) {
      word^=word<<13;word^=word>>17;word^=word<<5;
      byte=pass==0?0:pass==1?255:(u8)word;
    }
    script::show_native_frame(noise.data());
    retained.render(calc.snapshot(),true,&display_ui,&services);
    for(unsigned y=0;y<320;++y) for(unsigned x=0;x<320;++x)
      assert(retained.pixel(x,y)==bool(noise[y/8*320+x]&(1U<<(y%8))));
  }
  // A menu replaces the LCD buffer without publishing another canvas.
  // Returning to the same generation must restore every native pixel.
  const u32 generation=script::frame_revision();
  assert(display_ui.input('\t',calc) && display_ui.page()==Page::MAIN);
  retained.render(calc.snapshot(),true,&display_ui,&services);
  display_ui.calculator_page();
  assert(script::frame_revision()==generation);
  retained.render(calc.snapshot(),true,&display_ui,&services);
  for(unsigned y=0;y<320;++y) for(unsigned x=0;x<320;++x)
    assert(retained.pixel(x,y)==bool(noise[y/8*320+x]&(1U<<(y%8))));
  assert(script::input(0x1B) && !script::font_active());

  reset(calc, services);
  // Embedded text exceeds the module budget; SOURCE recipes must still
  // support both PRINT and INPUT against the immutable editor snapshot.
  std::string large;
  for (unsigned line = 1; line <= 100; ++line)
    large +=
        std::to_string(line) + " PRINT \"" + std::string(120, 'A') + "\"\n";
  large += "101 INPUT \"VALUE\",A\n102 .R5=A\n103 END\n";
  std::vector<u8> image(language_vm::MAX_MODULE);
  const language_vm::ResourceSource embedded{
      0, 0, language_vm::ResourceMode::EMBEDDED};
  assert(language_vm::compile(language_vm::Language::BASIC, large.data(),
                              (u16)large.size(), image.data(),
                              (u16)image.size(), true, &embedded)
             .error == language_vm::Error::FULL);
  source("/M61 Tests/large.tbi", large.c_str());
  source("/M61 Tests/resources.m61", "open large.tbi\nret\n");
  const char *answer = "42\n";
  services.set_pump(
      [](void *raw, u8 &key) {
        auto &next = *(const char **)raw;
        if (!*next)
          return false;
        key = (u8)*next++;
        return true;
      },
      &answer);
  assert(script::start("/M61 Tests/resources.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(reg(5) == 42);

  reset(calc, services);
  assert(files::mkdir("/M61 Tests/Turochamp"));
  for (const auto &file :
       std::filesystem::directory_iterator("programs/games/Turochamp"))
    if (file.is_regular_file())
      asset(
          file.path().c_str(),
          ("/M61 Tests/Turochamp/" + file.path().filename().string()).c_str());
  struct Game {
    Services *services;
    unsigned columns=26;
    bool menu = false, board = false;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
  } game{&services};
  services.set_pump(
      [](void *raw, u8 &key) {
        auto &game = *(Game *)raw;
        assert(std::chrono::steady_clock::now() < game.deadline);
        char row[Services::COLS + 1];
        char heading[Services::COLS + 1];
        game.services->row(0, heading);
        for (unsigned i = 0; i < 9; ++i) {
          game.services->row(i, row);
          if (!game.menu && std::strstr(game.services->path(), "menu.tbi") &&
              std::strstr(row, M8("ОК - НАЧАТЬ"))) {
            game.menu = true;
            key = '\n';
            return true;
          }
          if (game.menu && std::strstr(heading,game.columns==26?" a b c d e f g h":"abcdefgh") &&
              std::strstr(game.services->path(), "board.tbi") &&
              std::strstr(row, M8("ОК ВЫБОР"))) {
            game.board = true;
            const u8 *frame = game.services->graphics();
            assert(frame);
            assert(script::columns()==game.columns && script::rows()==(game.columns==26?10:9));
            if(game.columns==26) {
              const auto profile=script::text_profile();
              assert(profile.width==12 && profile.height==24 && profile.line_gap==0);
              char line[65];script::text_row(1,line,sizeof(line));
              // Two independently decoded glyphs form every square.
              assert(std::strlen(line)>=26 && (u8)line[2]>=0x80);
              const u8* native=script::native_frame();assert(native);
              unsigned ink=0;for(unsigned i=16*320;i<35*320;++i) ink+=native[i]!=0;
              assert(ink>500);
              if(const char* path=std::getenv("MK61_TEST_CHESS_FRAME")) {
                std::ofstream out(path,std::ios::binary);
                out.write((const char*)native,320*320/8);assert(out.good());
              }
            }
            unsigned ink = 0;
            for (unsigned i = 0; i < 1536; ++i)
              ink += frame[i] != 0;
            assert(ink > 300);
            key = 0x1B;
            return true;
          }
        }
        return false;
      },
      &game);
  assert(script::start("/M61 Tests/Turochamp/autoexec.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(game.menu && game.board && !script::font_active());
  // Optional high-resolution font missing: use the original 7x7 face and
  // original BASIC board without retaining a partial font session.
  assert(files::remove("/M61 Tests/Turochamp/Turochamp320.FMK"));
  game.menu=game.board=false;game.columns=27;
  game.deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
  assert(script::start("/M61 Tests/Turochamp/autoexec.m61"));
  until(calc, [] { return !m61_text::active(); });
  assert(game.menu && game.board && !script::font_active());

  reset(calc, services);
  assert(files::mkdir("/M61 Tests/High Noon"));
  for(const auto& file:std::filesystem::directory_iterator("programs/games/High Noon"))
    asset(file.path().string().c_str(),("/M61 Tests/High Noon/"+file.path().filename().string()).c_str());
  struct Noon {
    Services* services;
    unsigned columns=40,pauses=0;
    bool intro=false,receipt=false;
  } noon{&services};
  services.set_pump([](void* raw,u8& key) {
    auto& g=*(Noon*)raw;char line[65];
    if(!g.services->display_deferred()) for(unsigned row=0;row<10;++row) {
      g.services->row(row,line);
      if(!g.intro && std::strstr(line,M8("ПОКАЗАТЬ ИНСТРУКЦИЮ?"))) {
        assert(script::columns()==g.columns && script::rows()==10);
        g.intro=true;key=0x1B;return true;
      }
      if(std::strstr(g.services->path(),"reward.tbi") && g.pauses<3) {
        const char* label=g.pauses==0?M8("ЧЕК НА 20 000 ДОЛЛАРОВ."):
                          g.pauses==1?M8("ЧЕК НОМЕР "):M8("НЕ ТРАТЬТЕ ВСЁ СРАЗУ.");
        if(!std::strstr(line,label)) continue;
        if(g.pauses==1) {
          (void)g.services->graphics();
          const char* lines[]={"****************************************",nullptr,
            M8("КВИТАНЦИЯ КАССИРА - БАНК ДОДЖ-СИТИ"),M8("ВЫПЛАТИТЬ ПРЕДЪЯВИТЕЛЮ"),M8("СУММУ"),
            M8("ДВАДЦАТЬ ТЫСЯЧ ДОЛЛАРОВ----------$20,000"),"****************************************"};
          for(unsigned y=0;y<7;++y) if(lines[y]) {
            std::string expected=lines[y];expected.resize(40,' ');
            script::text_row(y,line,sizeof(line));assert(line==expected);
          }
          const u8* frame=script::native_frame();assert(frame);
          if(const char* path=std::getenv("MK61_TEST_NOON_FRAME")) {
            std::ofstream out(path,std::ios::binary);out.write((const char*)frame,12800);assert(out.good());
          }
          g.receipt=true;
        }
        ++g.pauses;key='\n';return true;
      }
    }
    return false;
  },&noon);
  assert(script::start("/M61 Tests/High Noon/autoexec.m61"));
  until(calc,[]{return !m61_text::active();});
  assert(noon.intro && !script::font_active());
  source("/M61 Tests/High Noon/check.m61","loadfont HighNoon320\nopen reward.tbi\nret\n");
  assert(script::start("/M61 Tests/High Noon/check.m61"));
  until(calc,[]{return !m61_text::active();});
  assert(noon.receipt && noon.pauses==3 && reg(14)==99 && !script::font_active());
  assert(files::remove("/M61 Tests/High Noon/HighNoon320.FMK"));
  noon.intro=false;noon.columns=48;
  assert(script::start("/M61 Tests/High Noon/autoexec.m61"));
  until(calc,[]{return !m61_text::active();});
  assert(noon.intro && !script::font_active());

  reset(calc, services);
  assert(files::mkdir("/M61 Tests/Bumblebee"));
  for(const auto& file:std::filesystem::directory_iterator("programs/games/Bumblebee"))
    asset(file.path().string().c_str(),("/M61 Tests/Bumblebee/"+file.path().filename().string()).c_str());
  services.set_pump([](void* raw,u8& key) {
    if(!std::strcmp(((Services*)raw)->page_name(),"VIEWER")) {key=0x1B;return true;}
    return false;
  },&services);
  const auto bee_visible=[](unsigned row) {
    char text[65];script::text_row(row,text,sizeof(text));
    return std::strstr(text,"-0008") || std::strstr(text,"8000-");
  };
  assert(script::start("/M61 Tests/Bumblebee/autoexec.m61"));
  until(calc,[&]{return script::font_active() && bee_visible(4);});
  assert(script::columns()==20 && script::rows()==10 && script::text_profile().height==32);
  assert(script::input(0x1B) && !script::font_active());
  // The enhancement is optional: a machine without the BASIC bootstrap keeps
  // the original pure-M61 game, ROM bytes and second-row sprite protocol.
  reset(calc,services);assert(files::remove("/M61 Tests/Bumblebee/display.tbi"));
  services.set_pump([](void* raw,u8& key) {
    if(!std::strcmp(((Services*)raw)->page_name(),"VIEWER")) {key=0x1B;return true;}
    return false;
  },&services);
  assert(script::start("/M61 Tests/Bumblebee/autoexec.m61"));
  until(calc,[&]{return !script::font_active() && bee_visible(1);});
  assert(script::input(0x1B));

  reset(calc, services);
  // A real CRC32+ZX0 image crosses bank zero, using the production decoder.
  std::vector<u8> plain = {1, 2, 3, 4, 5, 0x50};
  u32 crc = mk61_crc32::calculate(plain.data(), plain.size());
  std::vector<u8> packed = {(u8)crc, (u8)(crc >> 8), (u8)(crc >> 16),
                            (u8)(crc >> 24)},
                  work(4 * (plain.size() + 1));
  zx0::EncodeResult encoded;
  assert(zx0::encode(plain.data(), plain.size(), work.data(), work.size(),
                     {&packed,
                      [](void *p, u8 byte) {
                        ((std::vector<u8> *)p)->push_back(byte);
                        return true;
                      }},
                     encoded));
  assert(files::write("/M61 Tests/program.bin", packed.data(), packed.size()));
  source("/M61 Tests/binary.m61", "load 0110 program.bin\nret\n");
  assert(script::start("/M61 Tests/binary.m61"));
  until(calc, [] { return !m61_text::active(); });
  for (unsigned i = 0; i < plain.size(); ++i) {
    u8 byte = 0;
    assert(core_61::read_absolute_program(110 + i, byte) && byte == plain[i]);
  }

  reset(calc, services);
  program_load::reset();
  using Kind = terminal_protocol::ResultKind;
  assert(terminal_script::execute("hin 0000 0102").kind == Kind::OK);
  assert(terminal_script::execute("hin 0000 054Z").kind == Kind::ERROR);
  u8 opcode = 0;
  assert(core_61::read_absolute_program(0, opcode) && opcode == 1);
  assert(terminal_script::execute("if 0==1 unknown command").kind == Kind::OK);
  assert(terminal_script::execute("if 1==1 unknown command").kind ==
         Kind::ERROR);
  for (const char *denied :
       {"R0= 7", "poke X 7", "hin 0000 05", "open main.m61", "reinit", "run"})
    assert(terminal_script::execute(denied, true).kind == Kind::ERROR);
  const char *nested = "if r0==0 if 1<2 run :same-source";
  const auto result = terminal_script::execute(nested);
  assert(result.kind == Kind::GOTO_LABEL &&
         result.args == std::strstr(nested, "same-source"));
  assert(terminal_script::execute("R0= random").kind == Kind::OK &&
         reg(0) > 0 && reg(0) < 1);
  assert(terminal_script::execute("asm 0000 1 push 2 add hlt").kind ==
         Kind::OK);
  assert(terminal_script::execute("cmd 09").kind == Kind::OK);
  assert(terminal_script::execute("hin 0000 51050050").kind == Kind::OK);
  assert(terminal_script::execute("ins 0 01").kind == Kind::OK);
  assert(core_61::read_absolute_program(2, opcode) && opcode == 6);
  m61_text::cancel();
  script::reset_files();
  std::puts("PicoCalc shared M61: nested files, persistent languages, run, "
            "trap/context, bind/OK, font, binary, permissions PASS");
}
