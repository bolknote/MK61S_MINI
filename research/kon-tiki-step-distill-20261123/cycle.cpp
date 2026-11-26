// Observe the whole FIX/RUN session in the same device firmware as the first-program test.
#define boot cycle_boot
#define open_model cycle_open
#define predict cycle_first_unused
#define rom cycle_rom_unused
#include "native_bridge.cpp"
#undef boot
#undef open_model
#undef predict
#undef rom
using namespace mk61ai;
extern "C" {
struct EntireRun {
  unsigned finished, public_passed, attempts, count, final_size, state;
  std::uint8_t final_code[105], versions[5][105], sizes[5];
};
int run_cycle(const char *text,unsigned angle,const uint8_t *initial,unsigned n,
              const double *inputs,const double *expected,EntireRun *out) {
  *out={};if(!n||n>105||angle>2)return 0;
  agent->reset();session=Session{};session.id=1;session.attempt_limit=4;disk.files.clear();
  if(!set_task(session,text,false))return 0;
  session.intent=Intent::FIX;
  if(!accept_program(disk.store(),session,initial,n,true))return 0;
  for(unsigned i=0;i<2;i++){
    Example ex{};ex.angle=angle;ex.inputs=ex.expected_mask=0xffff;ex.has_expected=true;
    ex.expected=expected[16*i+15];ex.max_commands=128;ex.max_frames=1024;
    for(unsigned j=0;j<16;j++){ex.values[j]=inputs[16*i+j];ex.expected_values[j]=expected[16*i+j];}
    if(!set_example(session,i,ex))return 0;
  }
  agent->default_angle(angle);if(!agent->start())return 0;
  unsigned version=session.program.version;
  for(unsigned tick=0;agent->active();++tick){
    if(tick>=20000)return 0;
    agent->tick();
    if(session.program.version!=version){
      if(out->count>=5||session.program.size>105)return 0;
      version=session.program.version;out->sizes[out->count]=session.program.size;
      std::memcpy(out->versions[out->count++],session.program.bytes,session.program.size);
    }
  }
  out->finished=session.state==RunState::FINISHED;out->public_passed=passed_examples(session);
  out->state=unsigned(session.state);out->attempts=session.attempts;out->final_size=session.program.size;
  if(out->final_size>105)return 0;
  std::memcpy(out->final_code,session.program.bytes,out->final_size);return 1;
}
}
