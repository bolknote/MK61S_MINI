#include "calculator.hpp"
#include "ui.hpp"
#include "screen.hpp"
#include "terminal_key_sequence.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
using namespace picocalc;
const char* last_input="";
void settle(Calculator& calc) {
    for(unsigned n=0;n<8192;++n) { calc.tick();if(calc.idle() && !core_61::is_RUN()) return; }
    assert(false && "manual input failed to settle");
}
double value(const char* raw) {
    char number[32];unsigned used=0;
    if(raw[0]=='-') number[used++]='-';
    for(unsigned i=1;i<=9;++i) if(raw[i]!=' ') number[used++]=raw[i];
    number[used++]='e';number[used++]=raw[11]=='-'?'-':'+';
    number[used++]=raw[12];number[used++]=raw[13];number[used]=0;
    return std::strtod(number,nullptr);
}
double x() { char out[15];read_stack_register(X,out,nullptr);return value(out); }
double memory(unsigned reg) { char out[15];MK61Emu_ReadRegister(reg,out,nullptr);return value(out); }
void expected(double want) {
    const double tolerance=std::fmax(1.0,std::fabs(want))*1e-7;
    if(std::fabs(x()-want)>tolerance) std::fprintf(stderr,"manual input [%s] X=%.12g expected=%.12g\n",last_input,x(),want);
    assert(std::fabs(x()-want)<tolerance);
}
void key(Ui& ui,Calculator& calc,u8 code) {
    if(!ui.input(code,calc)) assert(ui.manual_input(code,calc));
    settle(calc);
}
void feed(Ui& ui,Calculator& calc,const char* text) {
    last_input=text;
    for(;*text;++text) key(ui,calc,(u8)*text);
}
void setup(Ui& ui,Calculator& calc,bool symbolic) {
    calc.init();Settings s;s.keyboard_mode=symbolic;ui.init(s);
    key(ui,calc,0x7F);assert(!core_61::edit_program);
}
void input_mode_test(bool symbolic) {
    Calculator calc;Ui ui;setup(ui,calc,symbolic);
    feed(ui,calc,"12\b3\r4+");expected(17);
    feed(ui,calc,"\x7f");feed(ui,calc,symbolic?"9sqrt":"9f-");expected(3);
    feed(ui,calc,"\x7f");feed(ui,calc,symbolic?"1ee-3\r":"1e-3\r");expected(.001);
    feed(ui,calc,"\x7f");feed(ui,calc,symbolic?"5neg\r":"5n\r");expected(-5);
    for(unsigned reg=10;reg<15;++reg) {
        key(ui,calc,0x7F);feed(ui,calc,"42");key(ui,calc,symbolic?'>':'s');
        key(ui,calc,(u8)('a'+reg-10));assert(std::fabs(memory(reg)-42)<1e-8);
        key(ui,calc,0x7F);key(ui,calc,symbolic?'<':'l');
        key(ui,calc,(u8)('A'+reg-10));expected(42);
    }
    const AngleUnit angle=MK61Emu_GetAngleUnit();
    if(!symbolic) { feed(ui,calc,"dat");assert(MK61Emu_GetAngleUnit()==angle); }
    key(ui,calc,0x1B);feed(ui,calc,"75");key(ui,calc,0x1B);expected(42);
    key(ui,calc,0x7F);feed(ui,calc,"3");
    const double original=x();feed(ui,calc,symbolic?"sq":"f");key(ui,calc,0x1B);
    assert(x()==original && !ui.calculator_input().pending());
    feed(ui,calc,"6\t");assert(ui.page()==Page::MAIN);expected(6);
    key(ui,calc,'\t');assert(!ui.calculator_input().pending());
    if(symbolic) {
        feed(ui,calc,"rad");assert(MK61Emu_GetAngleUnit()==RADIAN);
        feed(ui,calc,"degrees");assert(MK61Emu_GetAngleUnit()==DEGREE);
        feed(ui,calc,"Cx9v");expected(3);
        feed(ui,calc,"C x9 s q r t");expected(3);assert(!ui.calculator_input().error());
        feed(ui,calc,"Cx9\\/");expected(3);
        feed(ui,calc,"Cx5negabs");expected(5);
        feed(ui,calc,"Cx3\r2max");expected(3);
        feed(ui,calc,"Cx2pow10");expected(100);
        feed(ui,calc,"Cx0exp");expected(1);
        feed(ui,calc,"Cx100lg");expected(2);
        feed(ui,calc,"Cx1ln");expected(0);
        feed(ui,calc,"Cx30sin");expected(.5);
        feed(ui,calc,"Cx45tan");expected(1);
        feed(ui,calc,"Cx3x^2");expected(9);
        feed(ui,calc,"Cx4inv");expected(.25);
        feed(ui,calc,"prg");
        const struct { const char* text;u8 opcode; } encoded[]={
            {"pow10",0x15},{"exp",0x16},{"lg",0x17},{"ln",0x18},
            {"(+)" ,0x39},{"and",0x37},{"or",0x38},{"lastx",0x0F}};
        for(const auto& item:encoded) {
            const unsigned at=calc.snapshot().ip;feed(ui,calc,item.text);
            assert(core_61::get_code(core_61::get_ring_address(at))==item.opcode);
        }
        feed(ui,calc,"avt");
        feed(ui,calc,"Cx9");key(ui,calc,0x81);key(ui,calc,'-');expected(3);
        feed(ui,calc,"Cx9sqr");key(ui,calc,'z');assert(ui.calculator_input().error());
        key(ui,calc,'t');expected(3);
        feed(ui,calc,"prg");assert(core_61::edit_program);
        feed(ui,calc,"avt");assert(!core_61::edit_program);
    } else {
        feed(ui,calc,"fe");assert(core_61::edit_program);
        feed(ui,calc,"fn");assert(!core_61::edit_program);
        feed(ui,calc,"k");assert(ui.calculator_input().pending());
        key(ui,calc,0x1B);assert(!ui.calculator_input().pending());
    }
    key(ui,calc,0x82);key(ui,calc,'s');key(ui,calc,8);
    assert(!std::strcmp(ui.calculator_input().command(),"k"));
    key(ui,calc,0x1B);
    feed(ui,calc,symbolic?"goto42":"g42");assert(calc.snapshot().ip==42);
    feed(ui,calc,symbolic?"gotoa4":"ga4");assert(calc.snapshot().ip==104);
    feed(ui,calc,symbolic?"gotoa5":"ga5");assert(ui.calculator_input().error());
    key(ui,calc,0x1B);
    key(ui,calc,0x7F);feed(ui,calc,"12345678");
    key(ui,calc,'9');assert(ui.calculator_input().error());
    assert(!std::strcmp(ui.calculator_input().number(),"12345678"));
    key(ui,calc,0x1B);
    calc.set_memory_mode(1);
    feed(ui,calc,symbolic?"gotob1":"gb1");assert(calc.snapshot().ip==111);
}
}
void picocalc_calculator_input_test() {
    using namespace picocalc;
    input_mode_test(false);input_mode_test(true);
    Calculator calc;Ui ui;setup(ui,calc,true);
    key(ui,calc,'\t');key(ui,calc,0xB7);key(ui,calc,0xB7);key(ui,calc,'\r');
    assert(ui.page()==Page::SETTINGS && ui.count()==13);
    for(unsigned n=0;n<11;++n) key(ui,calc,0xB6);
    assert(ui.selected()==11);key(ui,calc,'\r');assert(ui.settings().keyboard_mode==0);
    key(ui,calc,0xB6);key(ui,calc,0xB7);assert(MK61Emu_GetAngleUnit()==RADIAN);
    key(ui,calc,0x1B);key(ui,calc,'\t');assert(ui.page()==Page::CALCULATOR);
    feed(ui,calc,"9f-");expected(3);
    setup(ui,calc,true);
    for(unsigned i=0;i<32;++i) assert(calc.input('\r'));
    assert(ui.manual_input('9',calc));
    for(char c:std::string("sqrt")) assert(ui.manual_input((u8)c,calc));
    assert(ui.calculator_input().error());settle(calc);
    key(ui,calc,' ');expected(3);assert(!ui.calculator_input().pending());
    const u8 invalid[]={'1','?'};assert(!calc.input_sequence(invalid,2));
    settle(calc);expected(3);
    Settings s;s.keyboard_mode=1;u8 page[SETTINGS_PAGE_BYTES];u32 seq;Settings decoded;
    encode_settings(s,7,page);assert(decode_settings(page,decoded,seq));assert(decoded.keyboard_mode==1);
    s.keyboard_mode=2;assert(!valid_settings(s));
    encode_settings(s,7,page);assert(!decode_settings(page,decoded,seq));
    page[44]=0xFF;u32 checksum=2166136261U;
    for(unsigned n=0;n<64;++n) checksum=(checksum^page[n])*16777619U;
    for(unsigned n=0;n<4;++n) page[64+n]=(u8)(checksum>>(8*n));
    assert(decode_settings(page,decoded,seq) && decoded.keyboard_mode==0);
    setup(ui,calc,false);key(ui,calc,'f');key(ui,calc,0x1B);
    feed(ui,calc,"9\r");feed(ui,calc,"9");
    Screen screen;assert(screen.render(calc.snapshot(),true,&ui));
    assert(!screen.render(calc.snapshot(),true,&ui));
    Ui reference_ui;reference_ui.init();Screen reference;reference.render(calc.snapshot(),true,&reference_ui);
    for(unsigned y=254;y<278;++y) for(unsigned x=0;x<320;++x)
        assert(screen.pixel(x,y)==reference.pixel(x,y) && "number editor must preserve the real X2 readout");
    key(ui,calc,'f');assert(screen.render(calc.snapshot(),true,&ui));
    key(ui,calc,0x1B);assert(screen.render(calc.snapshot(),true,&ui));
    // The existing raw API still selects RC through E after STORE.
    const char* raw="8se";while(*raw) { assert(calc.input((u8)*raw++));settle(calc); }
    assert(std::fabs(memory(12)-8)<1e-8);
    MK61Emu_ClearCodePage();
    std::puts("PicoCalc manual Keys/Commands: editing, RA-RE, prefixes, cancellation, exponent, PRG, queue atomicity and redraw PASS");
}
