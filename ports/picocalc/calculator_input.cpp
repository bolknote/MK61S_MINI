#include "calculator_input.hpp"
#include "calculator.hpp"
#include "input.hpp"
#include "terminal_key_sequence.hpp"
#include "cross_hal.h"
#include "mk8_literal.hpp"
#include <cstdio>
#include <cstring>

namespace picocalc {
namespace {
struct Command { const char* name; u8 opcode; };
constexpr Command commands[]={
    {"cx",0x0D},{"neg",0x0B},{"ee",0x0C},{"enter",0x0E},{"lastx",0x0F},
    {"x<>y",0x14},{"pow10",0x15},{"exp",0x16},{"e^x",0x16},
    {"lg",0x17},{"ln",0x18},{"asin",0x19},{"acos",0x1A},{"atan",0x1B},
    {"sin",0x1C},{"cos",0x1D},{"tan",0x1E},{"tg",0x1E},
    {"pi",0x20},{"sqrt",0x21},{"v",0x21},{"\\/",0x21},
    {"x^2",0x22},{"inv",0x23},{"x^y",0x24},{"roll",0x25},
    {"deg2min",0x26},{"deg2sec",0x2A},{"sec2deg",0x30},
    {"min2deg",0x33},{"cpy",0x3E},{"abs",0x31},{"|x|",0x31},{"sgn",0x32},
    {"int",0x34},{"frac",0x35},{"max",0x36},
    {"and",0x37},{"&",0x37},{"or",0x38},{"||",0x38},
    {"xor",0x39},{"(+)",0x39},{"not",0x3A},{"~",0x3A},{"rnd",0x3B},
    {"run",0x50},{"bp",0x51},{"goto",0x51},{"ret",0x52},{"pp",0x53},
    {"call",0x53},{"nop",0x54},{"avt",0xF0},{"prg",0xF1},
    {"degrees",0xF2},{"rad",0xF3},{"grad",0xF4},
    {"x!=0",0x57},{"l2",0x58},{"x>=0",0x59},{"l3",0x5A},
    {"l1",0x5B},{"x<0",0x5C},{"l0",0x5D},{"x=0",0x5E}
};
u8 lower(u8 code) { return code>='A' && code<='Z' ? code+'a'-'A' : code; }
bool enter(u8 code) { return code=='\r' || code=='\n'; }
bool escape(u8 code) { return code==0x1B || code==0xB1; }
bool address_command(u8 op) {
    return op==0x51 || op==0x53 || (op>=0x57 && op<=0x5E);
}
int reg(u8 code) {
    if(code>='0' && code<='9') return code-'0';
    if(code>='a' && code<='e') return code-'a'+10;
    return -1;
}
u8 reg_key(unsigned n) {
    static constexpr u8 letters[]={'.','n','e',0x7F,'\r'};
    return n<10 ? '0'+n : letters[n-10];
}
unsigned opcode_keys(u8 opcode,u8 out[4]) {
    // The legacy terminal table aliases these four functions to other F
    // keys. The calculator ROM assigns 10^x, e^x, lg, ln to F0..F3.
    if(opcode>=0x15 && opcode<=0x18) {
        out[0]='f';out[1]=(u8)('0'+opcode-0x15);return 2;
    }
    u32 packed=terminal_keys::sequence(opcode);
    unsigned size=0;
    while(size<4 && (packed&255)!=255) {
        const auto matrix=KeyPairs[packed&255];
        u8 code=0;
        for(const char candidate: "\r\x7F" "0123456789.+-*/enxfkrgcbsl[]") {
            const auto key=map_key((u8)candidate);
            if(key.valid() && key.angle==NONE && key.x==matrix.x && key.y==matrix.y) { code=(u8)candidate;break; }
        }
        out[size++]=code;packed>>=8;
    }
    return size;
}
}

void CalculatorInput::clear_command() {
    command_[0]=address_[0]=0;operation_=NONE;error_=false;prefix_=false;
}
void CalculatorInput::cancel() { number_[0]=0;clear_command(); }

bool CalculatorInput::number_key(u8 code) {
    unsigned length=std::strlen(number_);
    char* exponent=std::strchr(number_,'e');
    if(code=='e') {
        if(exponent) return false;
    } else if(code=='n') {
        unsigned sign=exponent ? unsigned(exponent-number_)+1 : 0;
        if(number_[sign]=='-') std::memmove(number_+sign,number_+sign+1,length-sign);
        else {
            if(length+1>=sizeof(number_)) return false;
            std::memmove(number_+sign+1,number_+sign,length-sign+1);number_[sign]='-';
        }
        return true;
    } else if(code=='.' || code==',') {
        if(exponent || std::strchr(number_,'.')) return false;
        if(!length) number_[length++]='0';
        code='.';
    } else {
        unsigned digits=0;
        const char* first=exponent?exponent+1:number_;
        for(const char* p=first;*p && *p!='e';++p) if(*p>='0' && *p<='9') ++digits;
        if(digits>=(exponent?2U:8U)) return false;
    }
    if(length+1>=sizeof(number_)) return false;
    number_[length]=code;number_[length+1]=0;return true;
}

bool CalculatorInput::emit(Calculator& calculator,const u8* keys,unsigned count) {
    u8 sequence[32];unsigned used=0;
    const char* p=number_;
    const bool negative=*p=='-';if(negative) ++p;
    while(*p && *p!='e') sequence[used++]=(u8)*p++;
    if(negative) sequence[used++]='n';
    if(*p=='e') {
        sequence[used++]='e';++p;
        const bool sign=*p=='-';if(sign) ++p;
        if(!*p) { error_=true;return false; }
        while(*p) sequence[used++]=(u8)*p++;
        if(sign) sequence[used++]='n';
    }
    if(used+count>sizeof(sequence)) { error_=true;return false; }
    if(count) std::memcpy(sequence+used,keys,count);
    used+=count;
    if(!calculator.input_sequence(sequence,used)) { error_=true;return false; }
    number_[0]=0;clear_command();return true;
}
bool CalculatorInput::finish(Calculator& calculator) {
    clear_command();return emit(calculator,nullptr,0);
}

bool CalculatorInput::execute(Calculator& calculator,u8 opcode) {
    if(opcode>=0xF2) {
        const u8 key=opcode==0xF2?'d':opcode==0xF3?'a':'t';return emit(calculator,&key,1);
    }
    if(opcode==0xF0 || opcode==0xF1) {
        const u8 keys[]={'f',opcode==0xF1?(u8)'e':(u8)'n'};
        if(!emit(calculator,keys,2)) return false;
        programming_=opcode==0xF1;return true;
    }
    if(opcode==0x0B && number_[0]) { clear_command();return number_key('n'); }
    if(opcode==0x0C && !programming_) {
        clear_command();return number_key('e');
    }
    if(opcode==0x0D) { cancel();const u8 key=0x7F;return emit(calculator,&key,1); }
    if(address_command(opcode)) {
        clear_command();operation_=opcode;return true;
    }
    u8 keys[4];const unsigned count=opcode_keys(opcode,keys);
    if(!emit(calculator,keys,count)) return false;
    return true;
}

bool CalculatorInput::operand(Calculator& calculator,u8 code) {
    if(operation_==REGISTER) {
        int index=reg(code);
        if(code=='.' || code==',') index=10;
        if(code=='n') index=11;
        if(enter(code)) index=14;
        if(code==0x7F || code==0xD4) index=13;
        if(index<0) return false;
        u8 keys[4];unsigned count=0;
        for(const char* p=command_;*p;++p) keys[count++]=(u8)*p;
        keys[count++]=reg_key(index);return emit(calculator,keys,count);
    }
    const unsigned size=std::strlen(address_);
    const int digit=reg(code);
    if(digit<0 || (size==1 && digit>9)) return false;
    if(!size) { address_[0]=code;address_[1]=0;return true; }
    const unsigned address=unsigned(reg((u8)address_[0]))*10+unsigned(digit);
    if(address>=core_61::program_steps()) return false;
    u8 keys[4];unsigned count=opcode_keys(operation_,keys);
    keys[count++]=reg_key(reg((u8)address_[0]));keys[count++]=code;
    return emit(calculator,keys,count);
}

bool CalculatorInput::prefix(Calculator& calculator,u8 code) {
    const u8 first=command_[0];
    if(first=='f' && (code=='e' || code=='n')) return execute(calculator,code=='e'?0xF1:0xF0);
    const int scan=controls::scan(code);
    if(scan<0) return false;
    if(first=='k') {
        static constexpr u8 indirect[]={'r','g','b','c','s','[','l',']'};
        for(u8 key:indirect) if(controls::scan(key)==scan) {
            command_[1]=key;command_[2]=0;operation_=REGISTER;return true;
        }
    }
    // Keep the shared opcode-to-matrix table authoritative for both modes.
    for(unsigned op=0;op<0x60;++op) {
        if(op>=0x40 && op<0x50) continue;
        u8 keys[4];const unsigned size=opcode_keys((u8)op,keys);
        if(size==2 && controls::scan(keys[0])==controls::scan(first) && controls::scan(keys[1])==scan)
            return execute(calculator,(u8)op);
    }
    return false;
}

bool CalculatorInput::token(Calculator& calculator,u8 code) {
    const unsigned size=std::strlen(command_);
    if(size+1>=sizeof(command_)) return false;
    command_[size]=code;command_[size+1]=0;
    const Command* exact=nullptr;bool partial=false;
    for(const auto& item:commands) if(!std::strncmp(item.name,command_,size+1)) {
        partial=true;if(item.name[size+1]==0) exact=&item;
    }
    if(!partial) { command_[size]=0;return false; }
    return exact ? execute(calculator,exact->opcode) : true;
}

bool CalculatorInput::input(u8 code,Calculator& calculator,bool symbolic) {
    code=lower(code);error_=false;
    if(calculator.idle()) programming_=core_61::edit_program;
    if(commands_!=symbolic) { if(!finish(calculator)) return true;commands_=symbolic; }
    if(escape(code)) { cancel();return true; }
    if(code==8) {
        char* edit=operation_!=NONE && operation_!=REGISTER ? address_ : command_[0]?command_:number_;
        const unsigned n=std::strlen(edit);
        if(n) edit[n-1]=0;
        else clear_command();
        if(operation_==REGISTER) {
            if(!command_[0]) clear_command();
            else if(command_[0]=='k' && !command_[1]) { operation_=NONE;prefix_=true; }
        }
        return true;
    }
    if(operation_!=NONE) {
        if(code!=' ' && !operand(calculator,code)) error_=true;
        return true;
    }
    if(command_[0]) {
        if(!prefix_ && (enter(code) || code==' ')) {
            for(const auto& item:commands) if(!std::strcmp(item.name,command_)) {
                if(!execute(calculator,item.opcode)) error_=true;
                return true;
            }
        }
        if(code==' ') return true;
        if(!(prefix_?prefix(calculator,code):token(calculator,code))) error_=true;
        return true;
    }
    if(code==0x7F || code==0xD4) { execute(calculator,0x0D);return true; }
    if(code==' ') { if(!emit(calculator,nullptr,0)) error_=true;return true; }
    if(enter(code)) { execute(calculator,0x0E);return true; }
    if(code>=0x81 && code<=0x88) {
        static constexpr u8 function[]={'f','k','r','g','c','b','l','s'};
        code=function[code-0x81];symbolic=false;
    }
    if(code==0x89 || code==0xB4) code='[';
    if(code==0x90 || code==0xB7) code=']';
    if((!symbolic && code=='f') || code=='k') {
        command_[0]=code;command_[1]=0;prefix_=true;
        // f/k are reserved physical prefixes in either mode.
        return true;
    }
    if(code=='<' || code=='>') {
        command_[0]=code=='<'?'l':'s';command_[1]=0;operation_=REGISTER;return true;
    }
    if((code>='0' && code<='9') || code=='.' || code==',') {
        if(programming_) { const u8 key=code==','?'.':code;emit(calculator,&key,1); }
        else if(!number_key(code)) error_=true;
        return true;
    }
    if(code=='+' || code=='-' || code=='*' || code=='/') {
        if(number_[0] && (number_[std::strlen(number_)-1]=='e' ||
            number_[std::strlen(number_)-1]=='-') && (code=='-' || code=='+')) {
            if(code=='-' && !number_key('n')) error_=true;
        } else emit(calculator,&code,1);
        return true;
    }
    if(!symbolic) {
        if(code=='s' || code=='l') { command_[0]=code;command_[1]=0;operation_=REGISTER;return true; }
        if(code=='e') { if(!execute(calculator,0x0C)) error_=true;return true; }
        if(code=='n') { if(!execute(calculator,0x0B)) error_=true;return true; }
        if(code=='g' || code=='c') { execute(calculator,code=='g'?0x51:0x53);return true; }
        if(code=='r' || code=='b' || code=='x' || code=='[' || code==']') {
            emit(calculator,&code,1);return true;
        }
        error_=true;return true;
    }
    if(!token(calculator,code)) error_=true;
    return true;
}

void CalculatorInput::hint(bool russian,bool symbolic,char out[80]) const {
    const char* text=nullptr;
    if(error_) text=russian?M8("Ошибка | Back: правка  Esc: отмена"):"Input error | Back: edit  Esc: cancel";
    else if(operation_==REGISTER) {
        const char* name=command_[0]=='s'?">":command_[0]=='l'?"<":command_;
        std::snprintf(out,80,"%s R_: 0-9, A-E",name);return;
    } else if(operation_!=NONE) {
        const char* name="";
        for(const auto& item:commands) if(item.opcode==operation_) { name=item.name;break; }
        std::snprintf(out,80,"%s %s_  00-99, A0-B1",name,address_);return;
    } else if(prefix_ && command_[0]=='f') text="F: - sqrt  * x^2  / inv  E PRG  N AUTO";
    else if(prefix_ && command_[0]=='k') text="K: E xor  N or  . and  Enter rnd";
    else if(command_[0]) {
        const char* completion="";
        for(const auto& item:commands) if(!std::strncmp(item.name,command_,std::strlen(command_))) { completion=item.name;break; }
        std::snprintf(out,80,"%s_  %s",command_,completion);return;
    } else if(number_[0]) text=russian?M8("Ввод числа | Back: цифра  Enter: В↑"):"Number | Back: digit  Enter: push";
    else text=symbolic?"Cx  sqrt/v  >A <A  x<0  (+)":"F1 F | F2 K | S/L: R0-RE | Del: Cx";
    std::snprintf(out,80,"%s",text);
}
}
