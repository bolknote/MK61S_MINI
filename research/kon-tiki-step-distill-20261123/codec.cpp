// Training-side codec uses the exact tokenizer, grammar and ROM from the frozen evaluator.
#define boot codec_boot
#define open_model codec_open
#define predict codec_predict_unused
#define rom codec_rom_unused
#include "native_bridge.cpp"
#undef boot
#undef open_model
#undef predict
#undef rom
#include <algorithm>
#include <cstdint>
using namespace mk61ai;
namespace {
SpecProtocol protocol;
}
extern "C" {
int encode_prompt(const char *task, unsigned angle, uint16_t *out) {
  char prompt[4096];
  if (!protocol.prompt(task,angle,prompt,sizeof prompt)) return -1;
  unsigned total=0;
  for (const char *p=prompt; *p;) {
    const char *end=std::strchr(p,'\n');
    end=end?end+1:p+std::strlen(p);
    std::string line(p,end); unsigned used=0;
    if (model->encode(line.c_str(),out+total,1016-total,used,false)!=ModelStatus::OK) return -1;
    total+=used; p=end;
  }
  out[total++]=30;
  for(auto token:SpecProtocol::HEADER) out[total++]=token;
  return int(total);
}
const char *literal_at(unsigned i) {return i<protocol.constants()?protocol.constant(i):nullptr;}
int encode_body(const char *s,uint16_t *out) {
  unsigned used=0;
  if (model->encode(s,out,512,used,false)!=ModelStatus::OK) return -1;
  out[used++]=30;
  return int(used);
}
int grammar_compile(const uint16_t *ids,unsigned len,const uint16_t *vocab,unsigned count,
                    uint32_t *masks,uint8_t *code) {
  protocol.reset();
  if(!protocol.accept(SpecProtocol::WRITE,"")||count>32)return -1;
  for(unsigned i=0;i<len;++i) {
    masks[i]=0;
    for(unsigned j=0;j<count;++j) {
      char piece[32];unsigned used=0;
      if(model->decode(vocab[j],piece,sizeof piece,used)==ModelStatus::OK && protocol.allows(vocab[j],piece))
        masks[i]|=(1u<<j);
    }
    char piece[32];unsigned used=0;
    if(model->decode(ids[i],piece,sizeof piece,used)!=ModelStatus::OK || !protocol.accept(ids[i],piece)) return -1;
  }
  Program p{};
  if(!protocol.ended() || !protocol.compile(p) || p.size>105) return -1;
  std::copy(p.bytes,p.bytes+p.size,code);return int(p.size);
}
int step_trace(const char *task,unsigned angle,uint16_t *ids,uint8_t *code,unsigned *length) {
  agent->reset();session=Session{};session.id=1;session.attempt_limit=1;disk.files.clear();
  agent->default_angle(angle);*length=0;
  if(!set_task(session,task,false)||!agent->start())return 0;
  unsigned count=0;
  constexpr uint16_t body_ids[]={18,19,20,21,22,23,24,25,26,27,35,36,37,38,39,40,223,973,1007,1218,1277,1503,1568};
  for(unsigned tick=0; agent->active()&&!session.program.version; ++tick) {
    if(tick>=4096)return -1;
    const bool decode=agent->phase()==Agent::Phase::DECODE;
    const auto before=std::strlen(session.reply);
    agent->tick();
    if(!decode)continue;
    if(count>=512)return -1;
    if(session.program.version){ids[count++]=SpecProtocol::END;continue;}
    if(!agent->active())continue;
    if(agent->phase()==Agent::Phase::HEADER){ids[count++]=SpecProtocol::WRITE;continue;}
    const auto after=std::strlen(session.reply);
    if(after<=before)return -1;
    unsigned matches=0;
    for(auto id:body_ids){
      char piece[32];unsigned n=0;
      if(model->decode(id,piece,sizeof piece,n)==ModelStatus::OK && n==after-before && !std::memcmp(session.reply+before,piece,n)){
        ids[count]=id;++matches;
      }
    }
    if(matches!=1)return -1;
    ++count;
  }
  if(!session.program.version)return 0;
  if(!count || ids[0]!=SpecProtocol::WRITE || ids[count-1]!=SpecProtocol::END)return -1;
  *length=session.program.size;std::copy(session.program.bytes,session.program.bytes+*length,code);
  return int(count);
}
}
