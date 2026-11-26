// Reuse the firmware test's memory and disk adapters with the production agent.
#define main firmware_evaluator_main
#include "tests/mk61_ai_eval.cpp"
#undef main
#include <memory>
namespace {
using namespace mk61ai;
std::vector<std::uint8_t> image, kv;
std::vector<std::uint64_t> workspace;
std::vector<std::uint32_t> parameters;
std::unique_ptr<Model> model;
std::unique_ptr<Agent> agent;
Disk disk;
Session session;
void new_agent() {
  model->reset();
  agent = std::make_unique<Agent>(session, disk.store(), *model);
  agent->spec_protocol(true);
  agent->arithmetic(Arithmetic::INT8);
}
}
extern "C" {
struct Prediction {
  unsigned prompt, prefill, reused, output, size, version, attempts;
  std::uint8_t code[105];
  char spec[1025];
};
int boot() { core_61::enable(); core_61::set_expanded_program_mode(false); return 1; }
int open_model(const char* path) {
  agent.reset(); model = std::make_unique<Model>();
  std::ifstream f(path, std::ios::binary);
  if (!f) return 0;
  image.assign(std::istreambuf_iterator<char>(f), {});
  if (model->open({&image, unsigned(image.size()), read_memory, nullptr}) != ModelStatus::OK) return 0;
  ComputeExecution execution{};
  execution.filter_head=true; execution.kernel=LinearKernel::SRAM; execution.tile_rows=28;
  model->execution(execution);
  kv.resize(model->cache_bytes()); workspace.resize((model->workspace_bytes()+7)/8);
  if (model->bind(workspace.data(),workspace.size()*8,{&kv,unsigned(kv.size()),read_memory,write_memory})!=ModelStatus::OK) return 0;
  const auto count=model->parameter_cache_bytes();
  parameters.resize((count+3)/4);
  if (count && model->cache_parameters(parameters.data(),parameters.size()*4)!=ModelStatus::OK) return 0;
  new_agent(); return 1;
}
int predict(const char* text, unsigned angle, bool cold, Prediction* out) {
  *out = {}; agent->reset(); session=Session{}; session.id=1; session.attempt_limit=1;
  disk.files.clear();
  if (cold) new_agent();
  agent->default_angle(angle);
  if (!set_task(session,text,false)) return 0;
  auto before=agent->metrics();
  bool started=agent->start(); // Only the neural SPEC path. No training or gold examples are visible.
  for (unsigned n=0; started && agent->active() && !session.program.version; ++n) {
    if (n>=4096) return 0;
    agent->tick();
  }
  auto after=agent->metrics();
  out->prompt=agent->prompt_size(); out->prefill=after.prefill_tokens-before.prefill_tokens;
  out->reused=after.reused_tokens-before.reused_tokens; out->output=after.output_tokens-before.output_tokens;
  out->attempts=session.attempts; out->version=session.program.version; out->size=session.program.size;
  if (out->size>105 || out->version>1 || out->attempts>1 || out->prompt+out->output>1024) return 0;
  std::memcpy(out->code,session.program.bytes,out->size);
  for(const auto& item:disk.files) {
    std::string event(item.second.begin(),item.second.end());
    if (event.rfind("MODEL_SPEC\n",0)!=0) continue;
    auto pos=event.find('\n',11);
    if(pos!=std::string::npos) std::snprintf(out->spec,sizeof out->spec,"%s",event.c_str()+pos+1);
  }
  return 1;
}
int rom(const std::uint8_t* bytes,unsigned size,unsigned angle,unsigned n,const double* inputs,
        const double* targets,unsigned* failure,double* actual,unsigned* mismatch) {
  if (!size || size>105 || angle>2 || !n) return -1;
  Program p{}; p.size=size;p.version=1;p.task_revision=1;std::memcpy(p.bytes,bytes,size);
  unsigned passed=0; *failure=n; *actual=0.; *mismatch=0;
  for(unsigned i=0;i<n;++i) {
    Example ex{}; ex.angle=angle;ex.max_commands=128;ex.max_frames=1024;ex.inputs=0xffff;
    ex.expected_mask=0xffff;ex.has_expected=true;ex.expected=targets[16*i+15];
    for(unsigned j=0;j<16;++j){ex.values[j]=inputs[16*i+j];ex.expected_values[j]=targets[16*i+j];}
    Result r=execute(p,ex,1);
    if (r.status==Execution::STOPPED && r.passed) ++passed;
    else if(*failure==n){*failure=i;*actual=r.x;*mismatch=r.mismatch;}
  }
  return int(passed);
}
}
