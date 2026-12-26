#include "services.hpp"
#include "native_display.hpp"
#include "loadable_module_abi.hpp"
#include "loadable_module_format.hpp"
#include "lcd_color.hpp"
#include "../sdk/portable/include/mk61_app.h"
#include "canvas.hpp"
#include "screen.hpp"
#include "ui_font.hpp"
#include "ui_font_service.hpp"
#include "basic_graphics.hpp"
#include "script.hpp"
#include "mk8_literal.hpp"
#include "keyboard_layout.hpp"
#include "fonts.hpp"
#include "input.hpp"
#include "keyboard_core.hpp"
#include "shared_memory_buffer.hpp"
#include "zx0.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
[[noreturn]] void failed(const char* text,unsigned line) {
    std::fprintf(stderr,"Pico contract line %u: %s\n",line,text);std::fflush(stderr);std::abort();
}
#define CHECK(test) ((test)?(void)0:failed(#test,__LINE__))
using namespace picocalc;
struct ColorCalls { unsigned frames=0,ends=0,clocks=0,scrolls=0,commits=0,inversions=0,pages=0;u32 hz=12000000,mode=0; };
void color_file_contract(void* context,const mk61_app_api&,const mk61_app_services& s) {
    auto& calls=*(ColorCalls*)context;
    const auto caps=s.call(MK61_SERVICE_CAPABILITIES,0,0,0,nullptr);
    CHECK(caps&MK61_SERVICE_CAP_COLOR_DISPLAY);CHECK(caps&MK61_SERVICE_CAP_FILE_BYTES);
    mk61_service_color_frame f{};
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PRESENT,0,sizeof(f),&f)==2);
    CHECK(calls.frames==1);
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PRESENT,0,sizeof(f)-1,&f));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PRESENT,1,sizeof(f),&f));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_END,0,sizeof(f),&f));
    CHECK(calls.frames==1 && !calls.ends);
    u32 hz=24000000;
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SPI_HZ,1,sizeof(hz),&hz));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SPI_HZ,0,sizeof(hz)-1,&hz));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SPI_HZ,0,sizeof(hz),nullptr));
    CHECK(!calls.clocks);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SPI_HZ,0,sizeof(hz),&hz)==24000000 && calls.clocks==1);
    u32 mode=1;
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_INVERT,1,sizeof(mode),&mode));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_INVERT,0,sizeof(mode)-1,&mode));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_INVERT,0,sizeof(mode),nullptr));
    CHECK(!calls.inversions);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_INVERT,0,sizeof(mode),&mode)==1 && calls.inversions==1 && calls.mode==1);
    mk61_service_color_pages pages{60,200};
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_BEGIN,0,sizeof(pages),&pages));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_BEGIN_V2,1,sizeof(pages),&pages));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_BEGIN_V2,0,sizeof(pages)-1,&pages));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_BEGIN_V2,0,sizeof(pages),nullptr));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGE_SELECT,1,sizeof(mode),&mode));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGE_SHOW,0,sizeof(mode)-1,&mode));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGE_SHOW,0,sizeof(mode),nullptr));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_END,0,sizeof(mode),&mode));
    CHECK(!calls.pages);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_BEGIN_V2,0,sizeof(pages),&pages)==1);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGE_SELECT,0,sizeof(mode),&mode)==1);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGE_SHOW,0,sizeof(mode),&mode)==1);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PAGES_END,0,0,nullptr)==1 && calls.pages==4);
    mk61_service_color_scroll scroll{22,250,0,18};
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_BEGIN,1,sizeof(scroll),&scroll));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_BEGIN,0,sizeof(scroll)-1,&scroll));
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_BEGIN,0,sizeof(scroll),nullptr));
    CHECK(!calls.scrolls);
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_BEGIN,0,sizeof(scroll),&scroll)==3 && calls.scrolls==1);
    CHECK(!s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_END,0,sizeof(scroll),&scroll));
    CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SCROLL_END,0,0,nullptr)==1 && calls.commits==1);
    std::vector<u8> raw(70000);for(unsigned i=0;i<raw.size();++i) raw[i]=(u8)(i*37);
    CHECK(files::write("/Contract/raw.rom",raw.data(),raw.size()));
    mk61_service_file_info info{};mk61_service_file_bytes r{"raw.rom",&info,0,sizeof(info)};
    const auto io=[&](u32 operation) { return s.call(MK61_SERVICE_FILE_BYTES,operation,0,sizeof(r),&r); };
    CHECK(io(MK61_FILE_BYTES_STAT) && info.size==raw.size() && !info.directory);
    u8 bytes[512]{};r.data=bytes;r.offset=65534;r.size=sizeof(bytes);
    CHECK(io(MK61_FILE_BYTES_READ) && !std::memcmp(bytes,raw.data()+65534,sizeof(bytes)));
    std::vector<u8> snapshot(170+64*(16384+11));
    for(unsigned i=0;i<snapshot.size();++i) snapshot[i]=(u8)(i^(i>>10));
    struct RawSource { const std::vector<u8>& raw; bool fail; } input{snapshot,false};
    auto read_binary=+[](void* context,u32 at,u8* out,u32 size)->int {
        const auto& source=*(const RawSource*)context;
        if((source.fail && at>=37000) || at>source.raw.size() || size>source.raw.size()-at) return 0;
        std::memcpy(out,source.raw.data()+at,size);
        return 1;
    };
    mk61_service_write_source binary_source{"new.szx",&input,read_binary,(u32)snapshot.size(),0};
    const auto save_binary=[&] {
        return s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_WRITE_SOURCE,0,sizeof(binary_source),&binary_source);
    };
    CHECK(save_binary());
    std::vector<u8> copy(snapshot.size());
    unsigned received=0;
    CHECK(files::read("/Contract/new.szx",copy.data(),copy.size(),received) && received==snapshot.size() && copy==snapshot);
    CHECK(!save_binary()); // Creating the same name never replaces it.
    input.fail=true;binary_source.name="interrupted.szx";
    CHECK(!save_binary());
    files::Entry absent{};
    CHECK(!files::stat("/Contract/interrupted.szx",absent));
    CHECK(!files::exists("/Contract/.MK61-0.TMP"));
    // A streamed create can itself read source files through the APP byte
    // service. This is used by bounded transfers that join large assets.
    CHECK(files::write("/Contract/part-a.bin",raw.data(),35000));
    CHECK(files::write("/Contract/part-b.bin",raw.data()+35000,35000));
    struct FileSource { const mk61_app_services* services;bool fail; } file_source{&s,false};
    auto read_parts=+[](void* context,u32 at,u8* out,u32 n)->int {
        const auto& input=*(const FileSource*)context;
        while(n) {
            const char* name=at<35000?"part-a.bin":"part-b.bin";
            const u32 offset=at<35000?at:at-35000;
            const u32 count=std::min(n,35000U-offset);
            if(input.fail && at>=35000)return 0;
            mk61_service_file_bytes request{name,out,offset,count};
            if(!count || !input.services->call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_READ,0,sizeof(request),&request))return 0;
            at+=count;out+=count;n-=count;
        }
        return 1;
    };
    mk61_service_write_source joined{"joined.bin",&file_source,read_parts,(u32)raw.size(),0};
    CHECK(s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_WRITE_SOURCE,0,sizeof(joined),&joined));
    std::vector<u8> joined_copy(raw.size());unsigned joined_used=0;
    CHECK(files::read("/Contract/joined.bin",joined_copy.data(),joined_copy.size(),joined_used));
    CHECK(joined_used==raw.size() && joined_copy==raw);
    CHECK(!s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_WRITE_SOURCE,0,sizeof(joined),&joined));
    joined.name="failed-join.bin";file_source.fail=true;
    CHECK(!s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_WRITE_SOURCE,0,sizeof(joined),&joined));
    CHECK(!files::stat("/Contract/failed-join.bin",absent));
    CHECK(files::remove("/Contract/joined.bin"));
    CHECK(files::remove("/Contract/part-a.bin"));CHECK(files::remove("/Contract/part-b.bin"));
    CHECK(files::mkdir("/Contract/Игры"));
    CHECK(files::write("/Contract/Игры/Игра.Z80",raw.data(),raw.size()));
    program_store::Entry media{};CHECK(script::register_file("/Contract/Игры/Игра.Z80",media));
    CHECK(media.type==program_store::ProgramType::EXTERNAL_BINARY && media.data_len==65534);
    char selected[384];std::memset(selected,'!',sizeof(selected));
    mk61_service_file_bytes resolved{nullptr,selected,media.id,sizeof(selected)};
    const auto path_call=[&] { return s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_PATH,0,sizeof(resolved),&resolved); };
    CHECK(path_call() && !std::strcmp(selected,M8("/Contract/Игры/Игра.Z80")));
    const auto actions=s.call(MK61_SERVICE_FILE_ACTIONS,media.id,0,0,nullptr);
    CHECK((actions&loadable_module::EXPLORER_CAN_RUN) && !(actions&loadable_module::EXPLORER_CAN_EDIT));
    mk61_service_file_bytes physical{selected,bytes,65534,sizeof(bytes)};
    CHECK(s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_READ,0,sizeof(physical),&physical));
    CHECK(!std::memcmp(bytes,raw.data()+65534,sizeof(bytes)));
    CHECK(s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_NATIVE,0,0,nullptr)==1);
    auto native=[&](u32 op,mk61_service_file_bytes& request) {
        return s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_NATIVE,op,sizeof(request),&request);
    };
    CHECK(native(MK61_FILE_BYTES_PATH,resolved)==1 && !std::strcmp(selected,"/Contract/Игры/Игра.Z80"));
    CHECK(native(MK61_FILE_BYTES_READ,physical)==1 && !std::memcmp(bytes,raw.data()+65534,sizeof(bytes)));
    CHECK(!native(MK61_FILE_BYTES_WRITE,physical));
    CHECK(!native(MK61_FILE_BYTES_STAT,r));
    CHECK(files::mkdir("/Contract/Album"));
    const char* names[] = {"1.mp3","音楽.txt","Живои\u0306.mp3","3.mp3"};
    for (auto name:names) CHECK(files::write((std::string("/Contract/Album/")+name).c_str(),raw.data(),8));
    mk61_service_file_bytes next{"/Contract/Album",&info,0,sizeof(info)};
    for (auto name:names) {
        CHECK(native(MK61_FILE_BYTES_CHILD,next)==1 && !std::strcmp(info.name,name));
        ++next.offset;
    }
    CHECK(native(MK61_FILE_BYTES_CHILD,next)==2);
    next.path="/Contract/absent";
    CHECK(!native(MK61_FILE_BYTES_CHILD,next));
    for (auto name:names) CHECK(files::remove((std::string("/Contract/Album/")+name).c_str()));
    CHECK(files::remove("/Contract/Album"));
    resolved.size=4;std::memset(selected,'!',sizeof(selected));
    CHECK(!path_call());for(char ch:selected) CHECK(ch=='!');
    resolved.size=sizeof(selected);resolved.offset=0x10000;CHECK(!path_call());
    resolved.offset=media.id;resolved.path="ignored";CHECK(!path_call());
    CHECK(files::remove("/Contract/Игры/Игра.Z80"));CHECK(files::remove("/Contract/Игры"));
    r.offset=69999;CHECK(!io(MK61_FILE_BYTES_READ));
    r.size=4097;CHECK(!io(MK61_FILE_BYTES_READ));
    CHECK(!s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_READ,1,sizeof(r),&r));
    // Sector writes preserve all bytes outside the requested existing range.
    r.offset=65534;r.size=512;std::memset(bytes,0xA5,sizeof(bytes));
    CHECK(io(MK61_FILE_BYTES_WRITE));std::memset(bytes,0,sizeof(bytes));
    CHECK(io(MK61_FILE_BYTES_READ));for(u8 value:bytes) CHECK(value==0xA5);
    r.offset=65533;r.size=1;CHECK(io(MK61_FILE_BYTES_READ) && bytes[0]==raw[65533]);
    r.offset=66046;CHECK(io(MK61_FILE_BYTES_READ) && bytes[0]==raw[66046]);
    r.offset=69999;r.size=2;CHECK(!io(MK61_FILE_BYTES_WRITE));
    r.offset=0;r.size=4097;CHECK(!io(MK61_FILE_BYTES_WRITE));
    r.path="missing.img";r.size=1;CHECK(!io(MK61_FILE_BYTES_WRITE));
    // A complete bitmap includes simultaneous modifiers/letters and releases
    // while leaving the ordinary event queue available to the APP.
    controls::clear();controls::event({1,'j'});controls::event({1,0xA5});
    u8 keys[32]{};
    CHECK(s.call(MK61_SERVICE_KEYBOARD,MK61_SERVICE_KEY_BITMAP,32,0,keys));
    CHECK((keys['j'/8]&(1U<<('j'&7))) && (keys[0xA5/8]&(1U<<(0xA5&7))));
    controls::event({3,'j'});controls::event({3,0xA5});
    CHECK(s.call(MK61_SERVICE_KEYBOARD,MK61_SERVICE_KEY_BITMAP,32,0,keys));
    for(u8 value:keys) CHECK(!value);
    CHECK(!s.call(MK61_SERVICE_KEYBOARD,MK61_SERVICE_KEY_BITMAP,31,0,keys));
    CHECK(files::remove("/Contract/raw.rom"));
}
void type(Services& s,const char* value) { while(*value) CHECK(s.input((u8)*value++)); }
void replace_prompt(Services& s,const char* value) {
    for(unsigned i=0;i<256;++i) s.input(8);
    type(s,value);s.input('\r');
}
std::string view(const Services& s) {
    std::string text;
    for(unsigned i=0;i<Services::ROWS;++i) { char row[Services::COLS+1];s.row(i,row);text+=row;text+='\n'; }
    return text;
}
u32 edit_hook(u32 op,mk61_service_edit_hook* e) {
    if(op==MK61_EDIT_MOVE) { CHECK(e->delta==-1);e->cursor=0;return 1; }
    if(op==MK61_EDIT_BACKSPACE) { e->source[0]=0;e->length=e->cursor=0;return 1; }
    return 0;
}
void buffers_contract(void* context,const mk61_app_api& api,const mk61_app_services& s) {
    auto& stale=*(u32*)context;
    CHECK(s.call(MK61_SERVICE_CAPABILITIES,0,0,0,nullptr)&MK61_SERVICE_CAP_BUFFERS);
    mk61_service_buffer r{};
    const auto call=[&](u32 operation){return s.call(MK61_SERVICE_BUFFER,operation,0,sizeof(r),&r);};
    r.handle=stale;if(stale) CHECK(!call(MK61_BUFFER_INFO));
    r={};r.size=12800;r.access=MK61_BUFFER_BLOCK;CHECK(call(MK61_BUFFER_ACQUIRE));stale=r.handle;
    CHECK(!s.call(MK61_SERVICE_BUFFER,MK61_BUFFER_INFO,1,sizeof(r),&r));
    CHECK(!s.call(MK61_SERVICE_BUFFER,MK61_BUFFER_INFO,0,sizeof(r)-1,&r));
    u8 bytes[512];
    for(u32 at=0;at<12800;at+=sizeof(bytes)) {
        for(unsigned i=0;i<sizeof(bytes);++i) bytes[i]=(u8)((at+i)*73);
        r.offset=at;r.size=sizeof(bytes);r.data=bytes;CHECK(call(MK61_BUFFER_WRITE));
    }
    CHECK(api.graphics_begin());r.offset=0;r.size=12800;CHECK(call(MK61_BUFFER_PRESENT));
    for(unsigned i=0;i<12800;++i) CHECK(canvas::frame()[i]==(u8)(i*73));
    r.size=12799;CHECK(!call(MK61_BUFFER_PRESENT));
    api.graphics_end();
    r.offset=1021;r.size=513;r.window=0;r.flags=MK61_BUFFER_WINDOW_WRITABLE;
    CHECK(call(MK61_BUFFER_WINDOW_OPEN));CHECK(!call(MK61_BUFFER_RELEASE));
    std::memset(r.data,0x5A,513);CHECK(call(MK61_BUFFER_WINDOW_COMMIT));
    CHECK(call(MK61_BUFFER_WINDOW_CLOSE));
    // Deliberately return with a pinned window: host cleanup must release it.
    r.window=0;CHECK(call(MK61_BUFFER_WINDOW_OPEN));
}
void native_contract(void* context,const mk61_app_api& api,const mk61_app_services& s) {
    auto& ui=*(Ui*)context;
    const auto sound_settings=ui.settings();auto quiet=sound_settings;quiet.key_sound=1;CHECK(ui.apply_settings(quiet));
    CHECK(api.beep(2000,100,100));const auto loud=script::tone_status();CHECK(loud.wrap && loud.level);
    CHECK(api.beep(2000,100,25));CHECK(script::tone_status().level==loud.level/4);
    quiet.key_sound=0;CHECK(ui.apply_settings(quiet));CHECK(api.beep(2000,100,100));CHECK(script::tone_status().level==loud.level);
    CHECK(s.call(MK61_SERVICE_SETTINGS,MK61_SERVICE_VOLUME,0,0,nullptr)==10);
    CHECK(api.beep(2000,100,0));CHECK(!script::tone_status().level);
    CHECK(!api.beep(65536,1,1) && !api.beep(1,65536,1) && !api.beep(1,0,1) && !api.beep(1,1,101));
    CHECK(ui.apply_settings(sound_settings));CHECK(api.beep(1,65535,100));CHECK(script::tone_status().software);
    api.sound_stop();CHECK(!script::tone_status().wrap && !script::tone_status().software);
    CHECK(!api.led_blink(0,1,1) && !api.led_blink(65536,1,1) && !api.led_blink(1,60001,1));
    CHECK(api.led_blink(65535,60000,60000) && script::led_status() && script::led_blinking());
    script::led_stop();CHECK(!script::led_status() && !script::led_blinking());
    for(unsigned hz=1;hz<=65535;++hz) {
        const auto plan=audio::plan(125000000,hz,10,100);
        CHECK((plan.software && plan.period_us && plan.on_us<=plan.period_us/4+1) ||
              (!plan.software && plan.wrap>0 && plan.wrap<=65536 && plan.divider16>=16 && plan.divider16<=4095 && plan.level<=plan.wrap/4+1));
    }
    CHECK(api.file_size(0xFFFFFFFF)==UINT32_MAX);
    CHECK(api.file_size(MK61_SERVICE_ROOT_ID)==UINT32_MAX);
    u8 bytes[128]{};
    CHECK(api.file_read(0xFFFFFFFF,0,bytes,1)==UINT32_MAX);
    program_store::Entry parent{};CHECK(script::register_file("/Contract",parent));
    const char* value=M8("Привет, ёж!\n");
    mk61_service_write write{M8("текст"),(const u8*)value,(u32)std::strlen(value),MK61_SERVICE_INVALID_ID};
    CHECK(s.call(MK61_SERVICE_FILE_WRITE,parent.id,MK61_SERVICE_INVALID_ID,MK61_SERVICE_FILE_TEXT,&write));
    const u32 id=write.id;
    CHECK(api.file_size(id)==std::strlen(value));
    CHECK(api.file_read(id,0,bytes,sizeof(bytes))==std::strlen(value));
    CHECK(!std::memcmp(bytes,value,std::strlen(value)));
    CHECK(api.file_read(id,3,bytes,4)==4 && !std::memcmp(bytes,value+3,4));
    CHECK(api.file_read(id,0,nullptr,0)==0);
    CHECK(api.file_read(id,0,nullptr,1)==UINT32_MAX);
    CHECK(api.file_read(id,0x10000,bytes,1)==UINT32_MAX);
    // Binary streamed writes must not pass through UTF-8 conversion. Failure
    // after the first block preserves the previously published file.
    {
    std::vector<u8> binary(4097);for(unsigned i=0;i<binary.size();++i) binary[i]=(u8)(i*73);
    struct Stream { std::vector<u8>* bytes;bool fail; } stream{&binary,false};
    mk61_service_write_source source{"save",&stream,[](void* raw,u32 at,u8* out,u32 n)->int {
        auto& r=*(Stream*)raw;if(r.fail && at>=256) return 0;
        if(at>r.bytes->size() || n>r.bytes->size()-at) return 0;
        std::memcpy(out,r.bytes->data()+at,n);return 1;
    },(u32)binary.size(),MK61_SERVICE_INVALID_ID};
    CHECK(s.call(MK61_SERVICE_FILE_WRITE_SOURCE,parent.id,MK61_SERVICE_INVALID_ID,MK61_SERVICE_FILE_URQ_SAVE,&source));
    const u32 save_id=source.id;CHECK(api.file_size(save_id)==binary.size());
    std::vector<u8> copied(binary.size());CHECK(api.file_read(save_id,0,copied.data(),copied.size())==copied.size() && copied==binary);
    stream.fail=true;binary[0]^=1;
    CHECK(!s.call(MK61_SERVICE_FILE_WRITE_SOURCE,parent.id,save_id,MK61_SERVICE_FILE_URQ_SAVE,&source));
    CHECK(source.id==MK61_SERVICE_INVALID_ID && api.file_read(save_id,0,copied.data(),copied.size())==copied.size());
    binary[0]^=1;CHECK(copied==binary);stream.fail=false;
    }
    unsigned used=0;
    CHECK(files::read("/Contract/текст.txt",bytes,sizeof(bytes),used));
    CHECK(used==std::strlen("Привет, ёж!\n") && !std::memcmp(bytes,"Привет, ёж!\n",used));
    // Eviction preserves logical M8 lengths and partial reads for every text type.
    for(const char* suffix:{".md",".foc",".tbi",".state.txt",".m61"}) {
        const auto path=std::string("/Contract/Russian")+suffix;
        CHECK(files::write_text(path.c_str(),value,std::strlen(value)));
        program_store::Entry entry{};CHECK(script::register_file(path.c_str(),entry));
        CHECK(entry.data_len==std::strlen(value));
        CHECK(api.file_read(entry.id,2,bytes,3)==3 && !std::memcmp(bytes,value+2,3));
        CHECK(api.file_size(id)==std::strlen(value));
    }
    char source[32]="abc";
    mk61_service_edit_key edit{};edit.source=source;edit.capacity=sizeof(source);
    edit.length=edit.cursor=3;edit.options=16;edit.key=keyboard_layout::MINI.left;
    edit.hook_mask=4;edit.hook=edit_hook;
    CHECK(s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&edit)==1 && edit.cursor==0 && edit.length==3);
    edit.key=keyboard_layout::MINI.esc;
    CHECK(s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&edit)==2);
    edit.key=keyboard_layout::MINI.cx;edit.hook_mask=8;
    CHECK(s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&edit)==1 && !edit.length && !source[0]);
    edit.shift=3;
    CHECK(!s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&edit));
    edit.shift=0;edit.hook=nullptr;
    CHECK(!s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&edit));
    const auto display=[&](u32 op,u32 b=0,u32 c=0,void* data=nullptr) {
        return s.call(MK61_SERVICE_DISPLAY,op,b,c,data);
    };
    const auto frame=[]() { return std::vector<u8>(script::frame(),script::frame()+1536); };
    CHECK(display(MK61_SERVICE_DISPLAY_GRAPHICS_MODE)==1);
    CHECK(display(MK61_SERVICE_DISPLAY_SUPPORTS_CURSOR)==1);
    api.display_clear();const auto empty=frame();
    display(MK61_SERVICE_DISPLAY_CURSOR_ON);CHECK(frame()!=empty);
    display(MK61_SERVICE_DISPLAY_CURSOR_OFF);CHECK(frame()==empty);
    display(MK61_SERVICE_DISPLAY_BLINK_ON);CHECK(frame()!=empty);
    display(MK61_SERVICE_DISPLAY_CURSOR_OFF);CHECK(frame()==empty);
    display(MK61_SERVICE_DISPLAY_BEGIN_UPDATE);
    CHECK(api.display_write_m8(0,0,"A",1));CHECK(frame()==empty);
    display(MK61_SERVICE_DISPLAY_END_UPDATE);CHECK(frame()!=empty);
    CHECK(!display(MK61_SERVICE_DISPLAY_WRITE,256) && !display(MK61_SERVICE_DISPLAY_WRITE,127));
    CHECK(!api.display_write_m8(0,0,"\x7f",1));
    const auto saved=ui.settings();
    for(const auto choice: {std::pair<unsigned,unsigned>{1,12},{1,14},{1,16},{4,16},{5,5},{0,14}}) {
        auto settings=saved;settings.ui_font_family=choice.first;settings.ui_font_size=choice.second;
        settings.ui_font_key=0;CHECK(ui.apply_settings(settings));
        CHECK(s.call(MK61_SERVICE_SETUP,MK61_SETUP_TEXT_MODE,1,0,nullptr));
        CHECK(display(MK61_SERVICE_DISPLAY_UI_TEXT_ACTIVE)==1);
        api.display_clear();
        auto info=fonts::info(settings);
        if(choice.first==4) CHECK(ui_font_service::call(4,16,MK61_UI_FONT_INFO,0,sizeof(info),&info));
        const unsigned rows=(64+info.line_gap)/(info.height+info.line_gap);
        CHECK(api.display_rows()==rows);
        CHECK(display(MK61_SERVICE_DISPLAY_UI_TEXT_WIDTH)==(choice.first==4?192:188));
        mk61_service_ui_glyph glyph{};CHECK(fonts::glyph(settings,'A',glyph));
        // Old APPs keep their original 192x64 Surface, including its retro face.
        if(choice.first==4) { glyph={};glyph.family=4;glyph.size=16;
            CHECK(ui_font_service::call(4,16,MK61_UI_FONT_GLYPH,'A',sizeof(glyph),&glyph)); }
        if(choice.first==4) {
            mk61_service_ui_font_info legacy_info{};
            CHECK(s.call(MK61_SERVICE_UI_FONT,MK61_UI_FONT_INFO,0,sizeof(legacy_info),&legacy_info));
            CHECK(!std::memcmp(&legacy_info,&info,sizeof(info)));
            mk61_service_ui_glyph wire{};wire.family=4;wire.size=16;
            CHECK(s.call(MK61_SERVICE_UI_FONT,MK61_UI_FONT_GLYPH,'A',sizeof(wire),&wire));
            CHECK(!std::memcmp(&wire,&glyph,sizeof(wire)));
        }
        CHECK(display(MK61_SERVICE_DISPLAY_MEASURE_UI_TEXT,0,0,(void*)"A")==glyph.advance);
        CHECK(display(MK61_SERVICE_DISPLAY_UI_LINE,0,0,(void*)"A"));
        std::vector<u8> expected(1536);
        const unsigned top=(64-(rows*info.height+(rows-1)*info.line_gap))/2;
        for(unsigned y=0;y<glyph.height;++y) for(unsigned x=0;x<glyph.width;++x) {
            if(glyph.pixels[y*((glyph.width+7)/8)+x/8] & (0x80>>(x%8))) {
                const unsigned px=(choice.first==4?0:2)+glyph.bearing_x+x;
                const unsigned py=top+info.ascent-glyph.bearing_y+y;
                expected[(py/8)*192+px]|=1<<(py%8);
            }
        }
        CHECK(frame()==expected);
    }
    CHECK(ui.apply_settings(saved));display(MK61_SERVICE_DISPLAY_END_UI_TEXT);
    CHECK(!display(MK61_SERVICE_DISPLAY_UI_TEXT_ACTIVE));
    CHECK(api.display_columns()==32 && api.display_rows()==8);
    std::vector<u8> bitmap(1536,0xA5);
    CHECK(api.graphics_begin() && api.graphics_present(bitmap.data(),bitmap.size()));
    CHECK(frame()==bitmap);
    CHECK(display(MK61_SERVICE_DISPLAY_WRITE,'Z'));CHECK(frame()==bitmap);
    api.graphics_end();CHECK(frame()!=bitmap && frame()!=empty);
    std::string lines;for(unsigned i=0;i<25;++i) lines+="a\n";
    mk61_service_editor editor{lines.c_str(),(u32)lines.size(),(u32)lines.size(),0,0};
    CHECK(s.call(MK61_SERVICE_EDITOR_SCROLL,0,0,0,&editor) && editor.top==36);
    CHECK(s.call(MK61_SERVICE_EDITOR_DRAW,0,0,0,&editor) && editor.top==36);
    editor.top=0x10000;CHECK(!s.call(MK61_SERVICE_EDITOR_SCROLL,0,0,0,&editor));
    const auto key=[&](u32 op,u32 value=0) { return s.call(MK61_SERVICE_KEYBOARD,op,value,0,nullptr); };
    // The streamed-write pump may have delivered preceding fixture events.
    while(api.key_poll()!=MK61_APP_KEY_NONE) {}
    controls::clear();
    controls::event({1,'1'});
    CHECK(key(MK61_SERVICE_KEY_ANY) && key(MK61_SERVICE_KEY_PRESSED,keyboard_layout::MINI.digit[1]));
    CHECK(key(MK61_SERVICE_KEY_IMMEDIATE,keyboard_layout::MINI.digit[1])==1);
    CHECK(key(MK61_SERVICE_KEY_IMMEDIATE,keyboard_layout::MINI.digit[1])==0);
    CHECK(key(MK61_SERVICE_KEY_POLL)==keyboard_layout::MINI.digit[1]);
    CHECK(key(MK61_SERVICE_KEY_LAST)==keyboard_layout::MINI.digit[1]);
    CHECK(key(MK61_SERVICE_KEY_POLL)==UINT32_MAX);
    controls::event({3,'1'});
    CHECK(key(MK61_SERVICE_KEY_GET,keyboard_core::RELEASE_MASK)==(keyboard_layout::MINI.digit[1]|keyboard_core::RELEASE_MASK));
    CHECK(!key(MK61_SERVICE_KEY_ANY));
    controls::event({1,'\r'});CHECK(key(MK61_SERVICE_KEY_POLL)==keyboard_layout::MINI.ok);
    CHECK(key(MK61_SERVICE_KEY_HANDOFF,keyboard_layout::MINI.ok));
    CHECK(key(MK61_SERVICE_KEY_HANDOFF_PENDING));
    controls::event({1,'\r'});controls::event({1,'2'});controls::event({3,'\r'});
    CHECK(!key(MK61_SERVICE_KEY_HANDOFF_PENDING));
    CHECK(key(MK61_SERVICE_KEY_GET,0)==keyboard_layout::MINI.digit[2]);
    controls::event({3,'2'});CHECK(api.key_poll()==MK61_APP_KEY_NONE);
    controls::event({1,'\r'});CHECK(api.key_poll()==MK61_APP_KEY_OK);controls::event({3,'\r'});
    CHECK(api.key_poll()==MK61_APP_KEY_NONE);
    controls::event({1,'3'});controls::event({3,'3'});
    CHECK(key(MK61_SERVICE_KEY_WAIT)==keyboard_layout::MINI.digit[3]);
    controls::event({1,'4'});CHECK(api.key_wait()==MK61_APP_KEY_DIGIT_4);
    CHECK(key(MK61_SERVICE_KEY_CLEAR_IMMEDIATE));
    CHECK(!key(MK61_SERVICE_KEY_IMMEDIATE,keyboard_layout::MINI.digit[4]));
    controls::event({3,'4'});CHECK(api.key_poll()==MK61_APP_KEY_NONE);
    CHECK(key(MK61_SERVICE_KEY_CLEAR_HOLD));CHECK(key(MK61_SERVICE_KEY_GET,17)==UINT32_MAX);
    // Physical QWERTY letters are literal input even where the calculator
    // has E/F/L aliases. An explicitly scanned USB key retains its identity.
    char qwerty[32]{};mk61_service_edit_key typed{};
    typed.source=qwerty;typed.capacity=sizeof(qwerty);typed.options=1;
    for(const char* c="hello fkl";*c;++c) {
        controls::event({1,(u8)*c});
        typed.key=(i32)key(MK61_SERVICE_KEY_GET,0);
        CHECK(typed.key==MK61_APP_KEY_RAW_BASE+*c);
        CHECK(s.call(MK61_SERVICE_EDITOR_KEY,0,0,0,&typed)==1);
        controls::event({3,(u8)*c});CHECK(key(MK61_SERVICE_KEY_GET,keyboard_core::RELEASE_MASK)==UINT32_MAX);
    }
    CHECK(!std::strcmp(qwerty,"hello fkl") && typed.length==9);
    controls::event({1,'L'});
    const u8 recall=(u8)keyboard_layout::MINI.p_to_x;
    const u8 recall_code=controls::from_scan(recall);
    controls::event({1,recall_code,recall},controls::Source::REMOTE);
    CHECK(key(MK61_SERVICE_KEY_GET,0)==MK61_APP_KEY_RAW_BASE+'L');
    CHECK(key(MK61_SERVICE_KEY_GET,0)==recall);
    CHECK(key(MK61_SERVICE_KEY_PRESSED,recall) && key(MK61_SERVICE_KEY_PRESSED,MK61_APP_KEY_RAW_BASE+'L'));
    CHECK(key(MK61_SERVICE_KEY_HANDOFF,recall));
    controls::event({3,recall_code,recall},controls::Source::REMOTE);
    CHECK(!key(MK61_SERVICE_KEY_HANDOFF_PENDING) && !key(MK61_SERVICE_KEY_PRESSED,recall));
    CHECK(key(MK61_SERVICE_KEY_PRESSED,MK61_APP_KEY_RAW_BASE+'L'));
    controls::event({3,'L'});CHECK(key(MK61_SERVICE_KEY_GET,keyboard_core::RELEASE_MASK)==UINT32_MAX);
    for(unsigned scan=0;scan<keyboard_core::KEY_COUNT;++scan) {
        const u8 code=controls::from_scan(scan);if(!code) continue;
        controls::event({1,code,(u8)scan},controls::Source::REMOTE);
        CHECK(key(MK61_SERVICE_KEY_GET,0)==scan && key(MK61_SERVICE_KEY_PRESSED,scan));
        controls::event({3,code,(u8)scan},controls::Source::REMOTE);
        CHECK(key(MK61_SERVICE_KEY_GET,keyboard_core::RELEASE_MASK)==(scan|keyboard_core::RELEASE_MASK));
        CHECK(!key(MK61_SERVICE_KEY_PRESSED,scan));
    }
    mk61_service_text_event text{};text.layout=1;
    const auto text_call=[&](u32 op){return s.call(MK61_SERVICE_TEXT_INPUT,op,0,sizeof(text),&text);};
    CHECK(text_call(MK61_TEXT_BEGIN));CHECK(!text_call(MK61_TEXT_BEGIN));
    for(const auto pair:{std::pair<u8,u8>{'`',0xB8},{'~',0xA8},{'q',0xE9},{'Q',0xC9},{'1','1'},{'!','!'}}) {
        controls::event({1,pair.first});CHECK(text_call(MK61_TEXT_POLL));
        CHECK(text.kind==MK61_TEXT_CHAR && text.value==pair.second && text.layout==1);
        controls::event({3,pair.first});CHECK(!text_call(MK61_TEXT_POLL));
    }
    controls::event({1,0x88});CHECK(text_call(MK61_TEXT_POLL) && text.kind==MK61_TEXT_LAYOUT && !text.layout);
    controls::event({2,0x88});CHECK(!text_call(MK61_TEXT_POLL));controls::event({3,0x88});
    controls::event({1,';'});CHECK(text_call(MK61_TEXT_POLL) && text.value==';');controls::event({3,';'});
    controls::event({1,'\r'});controls::event({2,'\r'});controls::event({1,'A'});controls::event({3,'\r'});
    CHECK(text_call(MK61_TEXT_POLL) && text.kind==MK61_TEXT_SUBMIT);
    CHECK(text_call(MK61_TEXT_POLL) && text.kind==MK61_TEXT_CHAR && text.value=='A');
    controls::event({3,'A'});CHECK(!text_call(MK61_TEXT_POLL));
    CHECK(text_call(MK61_TEXT_END) && !text_call(MK61_TEXT_POLL));
    CHECK(api.key_poll()==MK61_APP_KEY_NONE);
}
void filename_contract(void*,const mk61_app_api& base,const mk61_app_services& api) {
    char name[32];std::strcpy(name,M8("ёж"));mk61_service_save_target target{name,MK61_SERVICE_ROOT_ID};
    CHECK(api.call(MK61_SERVICE_FILE_SAVE_TARGET,MK61_SERVICE_FILE_TEXT,0,sizeof(name),&target));
    CHECK(!std::strcmp(name,M8("Привет.txt")) && target.parent==MK61_SERVICE_ROOT_ID);
    CHECK(base.key_poll()==MK61_APP_KEY_NONE);
}
void cancelled_filename_contract(void*,const mk61_app_api& base,const mk61_app_services& api) {
    char name[6];std::strcpy(name,"KEEP");mk61_service_save_target target{name,MK61_SERVICE_ROOT_ID};
    CHECK(!api.call(MK61_SERVICE_FILE_SAVE_TARGET,MK61_SERVICE_FILE_TEXT,0,sizeof(name),&target));
    CHECK(!std::strcmp(name,"KEEP") && base.key_poll()==MK61_APP_KEY_NONE);
}
void colored_text_contract() {
    struct Capture {
        std::vector<u16> pixels=std::vector<u16>(320*320,0x1234);
        unsigned frames=0,waits=0,ends=0;bool busy=true;
    } capture;
    Settings settings{};settings.ui_font_family=1;settings.ui_font_size=12;
    NativeDisplay display(settings,true);
    display.color_sink([](void* raw,u32 operation,const void* payload)->u32 {
        const auto* f=(const mk61_service_color_frame*)payload;
        auto& c=*(Capture*)raw;
        if(operation==MK61_COLOR_END) { ++c.ends;return 1; }
        CHECK(operation==MK61_COLOR_PRESENT && f);
        if(c.busy) { c.busy=false;return 2; }
        CHECK(f->format==(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE));
        CHECK(f->width && f->height==8 && f->pixel_bytes==((f->width+1)/2)*f->height);
        for(unsigned y=0;y<f->height;++y) for(unsigned x=0;x<f->width;++x) {
            const u8 packed=f->pixels[y*((f->width+1)/2)+x/2];
            const unsigned index=(x&1)?packed&15:packed>>4;
            c.pixels[(f->y+y)*320+f->x+x]=f->palette[index];
        }
        ++c.frames;return 1;
    },&capture,[](void* raw){++((Capture*)raw)->waits;},&capture);
    CHECK(display.call(MK61_SERVICE_DISPLAY_BEGIN_UI_TEXT,0,0,nullptr));
    display.call(MK61_SERVICE_DISPLAY_BEGIN_UPDATE,0,0,nullptr);
    display.call(MK61_SERVICE_DISPLAY_CLEAR,0,0,nullptr);
    CHECK(display.call(MK61_SERVICE_DISPLAY_UI_COLORS,0xFFFF,0x001F,nullptr));
    char text[33];std::memset(text,'W',32);text[32]=0;
    display.call(MK61_SERVICE_DISPLAY_UI_LINE,0,0,text);
    u16 colors[32];for(unsigned i=0;i<32;++i) colors[i]=(u16)(0x8000+i*67);
    CHECK(display.call(MK61_SERVICE_DISPLAY_UI_RUN_COLORS,0,32,colors));
    display.call(MK61_SERVICE_DISPLAY_END_UPDATE,0,0,nullptr);display.flush();
    CHECK(capture.frames>40 && capture.waits==1); // >16 foreground colors split a strip
    mk61_service_ui_glyph glyph{};CHECK(fonts::glyph(settings,'W',glyph));const unsigned advance=glyph.advance;
    std::vector<bool> found(32);
    for(unsigned y=0;y<12;++y) for(unsigned x=2;x<2+advance*32 && x<320;++x) {
        const bool ink=(canvas::frame()[y/8*320+x]>>(y%8))&1;
        const unsigned index=(x-2)/advance;
        CHECK(capture.pixels[y*320+x]==(ink?colors[index]:0x001F));
        if(ink) found[index]=true;
    }
    for(bool value:found) CHECK(value);
    const auto before=capture.pixels;
    const unsigned frames_before=capture.frames;
    char changed_line[]="ABC";
    display.call(MK61_SERVICE_DISPLAY_UI_LINE,1,0,changed_line);
    const unsigned pitch=fonts::info(settings).height+fonts::info(settings).line_gap;
    CHECK(capture.frames>frames_before && capture.frames-frames_before<10);
    for(unsigned y=0;y<320;++y) for(unsigned x=0;x<320;++x)
        if(y<pitch || y>=2*pitch) CHECK(capture.pixels[y*320+x]==before[y*320+x]);
    const unsigned unchanged_frames=capture.frames;
    display.call(MK61_SERVICE_DISPLAY_UI_LINE,1,0,changed_line);
    CHECK(capture.frames==unchanged_frames);
    std::puts("Native colored damage: changed-row strips, unchanged-row zero traffic, neighboring pixels preserved PASS");
    display.call(MK61_SERVICE_DISPLAY_END_UI_TEXT,0,0,nullptr);CHECK(capture.ends==1);
}
void themed_bitmap_contract() {
    Settings settings{};NativeDisplay display(settings,true);
    CHECK(!NativeDisplay::published_theme());
    CHECK(display.bitmap_begin());
    mk61_service_frame_theme request{};request.base=MK61_FRAME_SOFT;request.count=3;
    request.rects[0]={0,0,320,28,0,0,MK61_FRAME_WHITE};
    request.rects[1]={31,56,289,216,96,24,MK61_FRAME_GRID};
    request.rects[2]={33,81,94,22,0,0,MK61_FRAME_OCHRE};
    CHECK(display.call(MK61_SERVICE_DISPLAY_FRAME_THEME,sizeof(request),0,&request));
    CHECK(!NativeDisplay::published_theme()); // Changes become visible with the frame.
    CHECK(display.bitmap_present(canvas::frame(),canvas::BYTES));
    const auto* theme=NativeDisplay::published_theme();CHECK(theme);
    CHECK(theme->at(3,3)==lcd::Ink::WHITE);
    CHECK(theme->at(31,70)==lcd::Ink::LINE && theme->at(35,79)==lcd::Ink::LINE);
    CHECK(theme->at(40,84)==lcd::Ink::OCHRE && theme->at(140,85)==lcd::Ink::SOFT);
    request.rects[1].column_width=0;
    CHECK(!display.call(MK61_SERVICE_DISPLAY_FRAME_THEME,sizeof(request),0,&request));
    CHECK(theme->at(31,70)==lcd::Ink::LINE); // A rejected request is atomic.
    request.rects[1]={32,80,288,192,0,24,MK61_FRAME_STRIPES};
    request.rects[2]={33,105,94,22,0,0,MK61_FRAME_SELECTION};
    CHECK(display.call(MK61_SERVICE_DISPLAY_FRAME_THEME,sizeof(request),0,&request));
    CHECK(display.bitmap_present(canvas::frame(),canvas::BYTES));
    uint16_t backdrop[100];
    theme->background_row(32,109,100,backdrop);
    CHECK(backdrop[0]!=0 && backdrop[1]==0 && backdrop[95]!=0);
    CHECK(theme->at(40,109)==lcd::Ink::SELECTION);
    display.bitmap_end();CHECK(!NativeDisplay::published_theme());
    std::puts("Native bitmap theme: staged publication, grid colors and lifecycle PASS");
}
void explorer_app_exit_contract() {
    using namespace loadable_module;
    constexpr char media[] = "/Music/Соль.MP3";
    constexpr char handler[] = "/Programs/MP3/MP3.APP";
    CHECK((files::exists("/Music") || files::mkdir("/Music")) &&
          (files::exists("/Programs") || files::mkdir("/Programs")));
    CHECK(files::mkdir("/Programs/MP3"));
    const u8 image[] = {0x70,0x47,0,0};
    u8 work[256];
    std::vector<u8> container(HEADER_SIZE);
    zx0::EncodeResult packed{};
    CHECK(zx0::encode(image,sizeof(image),work,sizeof(work),{&container,[](void* context,u8 byte) {
        static_cast<std::vector<u8>*>(context)->push_back(byte);return true;
    }},packed));
    Header header{};
    header.kind=Kind::APPLICATION;
    header.compression=Compression::ZX0;
    header.flags=MK61_PORTABLE_APP_FLAG|MK61_APP_RELOCATABLE_FLAG|MK61_APP_ARMV6M_FLAG|MK61_APP_NATIVE_320_FLAG;
    header.load_address=MK61_PORTABLE_APP_ADDRESS;
    header.stored_size=header.code_stored_size=packed.output_size;
    header.memory_size=header.image_size=sizeof(image);
    header.stored_crc32=crc32(container.data()+HEADER_SIZE,packed.output_size);
    header.image_crc32=crc32(image,sizeof(image));
    header.handled_type_magic=program_store::make_type_magic('A','3');
    CHECK(encode_header(header,MAX_CONTAINER_SIZE,container.data()));
    CHECK(files::write(handler,container.data(),container.size()));
    CHECK(files::write(media,image,sizeof(image)));

    Calculator calculator;calculator.init();Services service;
    service.open(Action::EXPLORER,false,calculator);
    CHECK(service.input('/'));
    type(service,"/Music");
    CHECK(service.input('\r') && service.browser_count()==1);
    unsigned presentations=0;
    service.set_color_display([](void* context,u32 operation,const void* payload)->u32 {
        if(operation==MK61_COLOR_END) return 1;
        CHECK(operation==MK61_COLOR_PRESENT && lcd::valid_color(*(const mk61_service_color_frame*)payload));
        ++*static_cast<unsigned*>(context);return 1;
    },&presentations);
    enum class Display { COLOR, BITMAP, TEXT, ERROR } display=Display::COLOR;
    service.set_test_native_entry([](void* context,u16 document,const mk61_app_api& api,const mk61_app_services& s)->u32 {
        if(document!=0xFFFF) {
            char path[384];
            mk61_service_file_bytes request{nullptr,path,document,sizeof(path)};
            CHECK(s.call(MK61_SERVICE_FILE_BYTES,MK61_FILE_BYTES_PATH,0,sizeof(request),&request));
            CHECK(!std::strcmp(path,M8("/Music/Соль.MP3")));
        }
        switch(*static_cast<Display*>(context)) {
        case Display::COLOR: {
            CHECK(document!=0xFFFF);
            const u8 pixel=0x10;
            mk61_service_color_frame frame{};
            frame.pixels=&pixel;frame.pixel_bytes=frame.width=frame.height=1;
            CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PRESENT,0,sizeof(frame),&frame));
            CHECK(s.call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_END,0,0,nullptr));
            break;
        }
        case Display::BITMAP: {
            u8 frame[canvas::BYTES]{};frame[0]=1;
            CHECK(api.display_write_m8(0,0,"LOADING",7));
            CHECK(api.graphics_begin() && api.graphics_present(frame,sizeof(frame)));
            CHECK(api.display_clear() && script::native_frame()[0]==1);
            api.graphics_end();break;
        }
        case Display::TEXT:
            CHECK(api.graphics_begin());api.graphics_end();
            CHECK(api.display_write_m8(0,0,"RESULT",6));break;
        case Display::ERROR: return MK61_APP_INVALID_FILE;
        }
        return MK61_APP_OK;
    },&display);

    CHECK(service.input('\r') && presentations==1 && !std::strcmp(service.path(),handler));
    CHECK(!std::strcmp(service.page_name(),"BROWSER") && !std::strcmp(service.status(),""));
    char label[64];CHECK(service.browser_label(service.browser_selection(),label) && !std::strcmp(label,M8("Соль.MP3")));
    display=Display::BITMAP;
    CHECK(service.input('\r') && !std::strcmp(service.page_name(),"BROWSER"));
    display=Display::TEXT;
    CHECK(service.input('\r') && !std::strcmp(service.page_name(),"VIEWER"));
    script::text_row(0,label,sizeof(label));CHECK(!std::strncmp(label,"RESULT",6));
    CHECK(service.input(0x1B) && !std::strcmp(service.page_name(),"BROWSER"));
    display=Display::ERROR;
    CHECK(service.input('\r') && !std::strcmp(service.page_name(),"MESSAGE"));
    CHECK(!std::strcmp(service.status(),"APP returned an error"));
    service.set_test_native_entry(nullptr,nullptr);
    CHECK(files::remove(media) && files::remove(handler));
    CHECK(files::remove("/Music") && files::remove("/Programs/MP3"));
    std::puts("Explorer APP launch and exit: MP3 association, document ID, color/mono return, text and errors PASS");
}
}
void picocalc_contract_test() {
    colored_text_contract();
    themed_bitmap_contract();
    explorer_app_exit_contract();
    {
        // The isolated contract target starts with a freshly formatted card.
        CHECK(files::mkdir("/ContractProbe"));
        Calculator calculator;calculator.init();Services service;
        const auto baseline=shared_memory::buffer_statistics();
        service.open(Action::EXPLORER,false,calculator);
        CHECK(service.browser_count() && shared_memory::buffer_statistics().internal_used>=
            baseline.internal_used+Services::BROWSER_PAGE_SIZE*sizeof(files::Entry));
        struct State { Services* service;usize used; } state{&service,baseline.internal_used};
        service.test_native_contract([](void* raw,const mk61_app_api&,const mk61_app_services&) {
            auto& state=*(State*)raw;
            CHECK(!state.service->browser_count());
            CHECK(shared_memory::buffer_statistics().internal_used==state.used);
        },&state,true);
        // Returning to the Explorer can rebuild its catalog normally.
        service.tick();CHECK(service.browser_count());CHECK(service.input(0x1B));service.tick();
        CHECK(shared_memory::buffer_statistics().internal_used==baseline.internal_used);
        CHECK(files::remove("/ContractProbe"));
    }
    {
        Settings settings{};settings.ui_font_family=1;settings.ui_font_size=16;
        CHECK(script::text_profile({8,5,8,0}));
        NativeDisplay display(settings,true);
        CHECK(display.width()==320 && display.height()==320 && display.rows()>10);
        if(display.columns()!=19 || fonts::cell_width(settings)!=16)
            std::fprintf(stderr,"native mono cols=%u cell=%u\n",display.columns(),fonts::cell_width(settings));
        CHECK(display.columns()==19 && fonts::cell_width(settings)==16);
        const char* wide=M8("ЖЩЮ←");CHECK(display.write(0,0,wide,4));
        const ui_font::Face ark{ui_font::Family::PIXEL,ui_font::Size::PX16};
        std::vector<u8> mono(12800);
        for(unsigned i=0;i<4;++i) {
            const auto g=ui_font::glyph(ark,mk8::codepoint((u8)wide[i]));
            for(unsigned y=0;y<g.height;++y) for(unsigned x=0;x<g.width;++x)
                if(font_glyph::pixel(g,x,y)) canvas::pixel(mono.data(),2+i*16+(16-g.advance)/2+g.bearing_x+x,ui_font::metrics(ark).ascent-g.bearing_y+y);
        }
        CHECK(!std::memcmp(mono.data(),canvas::frame(),12800));
        CHECK(display.call(MK61_SERVICE_DISPLAY_BEGIN_UI_TEXT,0,0,nullptr));
        char label[16];std::strcpy(label,M8("ЯЁg"));CHECK(display.call(MK61_SERVICE_DISPLAY_UI_LINE,12,0,label));
        mk61_service_ui_glyph glyph{};CHECK(fonts::glyph(settings,0x042F,glyph));
        const unsigned pitch=fonts::info(settings).height+fonts::info(settings).line_gap;
        for(unsigned y=0;y<glyph.height;++y) for(unsigned x=0;x<glyph.width;++x) {
            const int px=2+glyph.bearing_x+x,py=12*pitch+fonts::info(settings).ascent-glyph.bearing_y+y;
            CHECK(bool(canvas::frame()[py/8*320+px]&(1U<<(py&7)))==bool(glyph.pixels[y*((glyph.width+7)/8)+x/8]&(0x80U>>(x&7))));
        }
        const auto text=std::vector<u8>(canvas::frame(),canvas::frame()+12800);
        CHECK(display.bitmap_begin());mk61_service_framebuffer frame{};
        CHECK(display.call(MK61_SERVICE_DISPLAY_FRAMEBUFFER,sizeof(frame),0,&frame));
        CHECK(frame.width==320 && frame.height==320 && frame.bytes==12800 && frame.pixels==canvas::frame());
        std::memset(frame.pixels,0,frame.bytes);canvas::pixel(frame.pixels,319,319);canvas::pixel(frame.pixels,319,0);
        CHECK(display.bitmap_present(frame.pixels,frame.bytes));
        CHECK(!display.bitmap_present(frame.pixels,1536));
        CHECK(script::native_frame()[39*320+319]==128);
        display.bitmap_end();CHECK(!std::memcmp(text.data(),canvas::frame(),12800));
        display.clear();
        std::string wrap(40,'W');CHECK(display.call(MK61_SERVICE_DISPLAY_PRINT,0,0,wrap.data()));
        std::vector<u8> flowed(12800);unsigned x=2,y=0;
        for(char cp:wrap) {
            const auto g=ui_font::glyph(ark,cp);if(x+g.advance>318) {x=2;y+=19;}
            canvas::glyph(flowed.data(),settings,cp,x,y);x+=g.advance;
        }
        CHECK(!std::memcmp(flowed.data(),canvas::frame(),12800));
        CHECK(display.call(MK61_SERVICE_DISPLAY_UI_LINE,0,(0x2192U<<8)|'>',(void*)"A"));
        mk61_service_ui_glyph arrow{};CHECK(fonts::glyph(settings,0x2192,arrow));
        for(unsigned y=0;y<arrow.height;++y) for(unsigned x=0;x<arrow.width;++x)
            CHECK(bool(canvas::frame()[(fonts::info(settings).ascent-arrow.bearing_y+y)/8*320+318-arrow.advance+arrow.bearing_x+x] &
                (1U<<((fonts::info(settings).ascent-arrow.bearing_y+y)%8)))==bool(arrow.pixels[y*((arrow.width+7)/8)+x/8]&(0x80U>>(x&7))));
    }

    using namespace picocalc;
    CHECK(files::mkdir("/Contract") && files::mkdir("/Contract/target"));
    for(unsigned i=0;i<18;++i) {
        char name[64];std::snprintf(name,sizeof(name),"/Contract/Find%02u.txt",i);
        CHECK(files::write_text(name,"Move me",7));
    }
    CHECK(files::write_text("/Contract/ЁЖ.txt","Russian name",12));
    Calculator calculator;calculator.init();Ui ui;ui.init();static Services s;s.set_ui(ui);
    s.open(Action::EXPLORER,false,calculator);s.new_document(Document::TEXT);
    type(s,"\x88Ghbdtn");CHECK(view(s).find(M8("Привет"))!=std::string::npos);
    CHECK(s.save_document("/Contract/target/русский.txt"));s.input(0x88);
    s.open(Action::EXPLORER,false,calculator);CHECK(s.enter_directory("/Contract"));
    s.input(0x84);for(unsigned i=0;i<256;++i) s.input(8);
    type(s,"\x88`;\x08;");CHECK(view(s).find(M8("ёж"))!=std::string::npos && s.cursor_column()==2);
    s.input('\r');CHECK(files::exists("/Contract/ёж"));s.input(0x86);type(s,"~:");s.input('\r');
    CHECK(view(s).find(M8("ёж"))!=std::string::npos);
    s.input(0x86);s.input(0x88);s.input(0x1B);s.filter_directory("");
    s.filter_directory("ёж");CHECK(view(s).find(M8("ЁЖ.txt"))!=std::string::npos);
    s.filter_directory("FiNd");CHECK(view(s).find("Find00.txt")!=std::string::npos);
    for(unsigned i=0;i<9;++i) s.input(0xB7);
    CHECK(s.browser_offset()==9 && s.browser_selection()==0);
    CHECK(view(s).find("Find09.txt")!=std::string::npos && view(s).find("Find00.txt")==std::string::npos);
    s.input(0x1B);CHECK(std::strcmp(s.page_name(),"BROWSER")==0 && view(s).find("? FiNd")==std::string::npos);
    s.input(0x86);CHECK(std::strcmp(s.page_name(),"PROMPT")==0);type(s,"find17");s.input('\r');
    CHECK(view(s).find("Find17.txt")!=std::string::npos && view(s).find("Find16.txt")==std::string::npos);
    s.input(0xB6);s.input(0x81);for(unsigned i=0;i<4;++i) s.input(0xB6);s.input('\r');
    CHECK(std::strcmp(s.page_name(),"PROMPT")==0);replace_prompt(s,"/Contract/target");
    CHECK(!files::exists("/Contract/Find17.txt") && files::exists("/Contract/target/Find17.txt"));
    CHECK(files::write_text("/Contract/Find17.txt","original",8));s.filter_directory("find17");s.input(0xB6);s.input(0x87);
    replace_prompt(s,"target");CHECK(std::strcmp(s.page_name(),"MESSAGE")==0);
    char bytes[32];unsigned used=0;
    CHECK(files::read_text("/Contract/Find17.txt",bytes,sizeof(bytes),used) && !std::strcmp(bytes,"original"));
    CHECK(files::read_text("/Contract/target/Find17.txt",bytes,sizeof(bytes),used) && !std::strcmp(bytes,"Move me"));
    s.input(0x1B);s.input(0x1B);s.input(0x1B);
    script::attach(calculator,s);CHECK(script::text_profile({8,5,8,0}));
    CHECK(script::columns()==20 && script::rows()==10);
    const char* wide=M8("ЖЩЮ←");script::show_text(wide);
    Settings font{};font.ui_font_family=1;font.ui_font_size=16;
    std::vector<u8> expected(12800);
    for(unsigned i=0;i<4;++i) {
        mk61_service_ui_glyph g{};CHECK(fonts::glyph(font,mk8::codepoint((u8)wide[i]),g));
        canvas::glyph(expected.data(),font,mk8::codepoint((u8)wide[i]),i*16+(16-g.advance)/2,20);
    }
    CHECK(!std::memcmp(expected.data(),script::native_frame(),12800));
    basic_graphics::Request graph{};graph.operation=basic_graphics::Operation::TEXT;
    graph.count=2;graph.args[0]=8;graph.args[1]=100;graph.text=wide;graph.length=4;
    CHECK(s.graph_request(graph)==basic_graphics::Result::OK && graph.value==19);
    std::fill(expected.begin(),expected.end(),0);
    canvas::text(expected.data(),font,wide,8,100);
    CHECK(!std::memcmp(expected.data(),s.native_graphics(),12800));
    s.new_document(Document::TEXT);
    std::string long_line;for(unsigned i=0;i<30;++i) long_line+=M8("Щ");
    CHECK(files::write_text("/Contract/wide.txt",long_line.c_str(),long_line.size()));
    CHECK(s.load_document("/Contract/wide.txt",true));s.input(0xD5);
    char visible[Services::COLS+1];s.row(0,visible);
    CHECK(s.cursor_column()==std::strlen(visible) && fonts::text_width(font,visible,std::strlen(visible))+8<=304);
    Screen screen;screen.render(calculator.snapshot(),true,&ui,&s);
    for(unsigned i=0,x=8;i<std::strlen(visible);++i) {
        mk61_service_ui_glyph g{};CHECK(fonts::glyph(font,mk8::codepoint((u8)visible[i]),g));
        for(unsigned y=0;y<g.height;++y) for(unsigned dx=0;dx<g.width;++dx)
            CHECK(screen.pixel(x+g.bearing_x+dx,42+fonts::info(font).ascent-g.bearing_y+y)==bool(g.pixels[y*((g.width+7)/8)+dx/8]&(0x80U>>(dx&7))));
        x+=g.advance;
    }
    CHECK(script::text_profile({8,5,8,0}));s.test_native_contract(native_contract,&ui);
    ColorCalls color_calls;
    s.set_color_display([](void* raw,u32 operation,const void* payload) -> u32 {
        auto& c=*(ColorCalls*)raw;
        if(operation==MK61_COLOR_SPI_HZ) { std::memcpy(&c.hz,payload,sizeof(c.hz));++c.clocks;return c.hz; }
        if(operation==MK61_COLOR_INVERT) { std::memcpy(&c.mode,payload,sizeof(c.mode));++c.inversions;return 1; }
        if(operation==MK61_COLOR_PAGES_BEGIN_V2 || operation==MK61_COLOR_PAGE_SELECT ||
           operation==MK61_COLOR_PAGE_SHOW || operation==MK61_COLOR_PAGES_END) {++c.pages;return 1;}
        if(operation==MK61_COLOR_SCROLL_BEGIN) {++c.scrolls;return 3;}
        if(operation==MK61_COLOR_SCROLL_END) {++c.commits;return 1;}
        if(operation==MK61_COLOR_PRESENT) { ++c.frames;return 2; }
        if(operation==MK61_COLOR_END) { ++c.ends;c.hz=12000000; }
        return 1;
    },&color_calls);
    s.test_native_contract(color_file_contract,&color_calls,true);
    CHECK(color_calls.ends==1 && color_calls.clocks==1 && color_calls.hz==12000000);s.set_color_display(nullptr,nullptr);
    const auto active_buffers=shared_memory::buffer_statistics().active;u32 stale_buffer=0;
    s.test_native_contract(buffers_contract,&stale_buffer,true);s.test_native_contract(buffers_contract,&stale_buffer,true);
    CHECK(shared_memory::buffer_statistics().active==active_buffers && !shared_memory::buffer_statistics().pinned);
    const char* keys="\x08\x08\x88Ghbdtn\x88.txt\r";
    s.set_pump([](void* context,u8& code) { auto& next=*(const char**)context;if(!*next) return false;code=(u8)*next++;return true; },&keys);
    s.test_native_contract(filename_contract,nullptr);CHECK(!*keys);
    keys="\x08\x08\x08\x08TOO-LONG\r\x1b";s.test_native_contract(cancelled_filename_contract,nullptr);CHECK(!*keys);
    s.set_pump(nullptr,nullptr);
    CHECK(files::mkdir("/Contract/gone"));s.open(Action::EXPLORER,false,calculator);
    CHECK(s.enter_directory("/Contract/gone") && files::remove("/Contract/gone"));
    s.open(Action::EXPLORER,false,calculator);
    CHECK(!std::strcmp(s.page_name(),"BROWSER") && !s.browser_has_parent() && s.browser_count());
    std::puts("PicoCalc public contract: browser search/move, M8 APP I/O, shared editor hooks/scrolling, atomic display/cursor/UI raster, bitmap restoration, raw key press/release/immediate/handoff PASS");
}
