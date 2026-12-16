"""Instrument the frozen v2 host evaluator in a private build directory."""
from pathlib import Path
import argparse
import hashlib
import shutil
import subprocess as sp
import sys

HERE = Path(__file__).resolve().parent
SERVER = Path.home()/"kon-tiki-trit-activations-20261202.gIWJqYdf"
PIN = "99efdefeb77eb4bf8945001468f63cab4aa32491"
V1 = "1c7f9e35fd9ed2f94e667266c2a9e47cfc813a457f239340083a5020f8d6f030"
V2 = "e1cd056c468caac4d1e2cf5b6cdd0c6695b0191cdcd81004b6d774ca650cd0ac"
BRIDGE = "02a98b25f35ecab855ab391f720a2fc15216524259b95b4944038191889d6b66"

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def one(s,a,b):
    if s.count(a)!=1:
        raise ValueError(f'not a unique anchor: {a}')
    return s.replace(a,b)

def build(out, remote, vnni, capture, oracle=False):
    out.mkdir(exist_ok=True,parents=True)
    fw=out/"firmware"
    code=fw/"code"
    src=code/"mk61_ai_model.cpp"
    bridge=out/"native_bridge.cpp"
    if remote:
        shutil.copytree(SERVER/"firmware",fw,dirs_exist_ok=True)
        shutil.copyfile(SERVER/bridge.name,bridge)
    else:
        repo=HERE.parents[1]
        fw.mkdir(exist_ok=True)
        archive=sp.check_output(["git","archive",PIN,"code","tests"],cwd=repo)
        sp.run(["tar","-xf","-","-C",str(fw)],input=archive,check=True)
        shutil.copyfile(HERE.parent/"kon-tiki-q4-retest-20261123"/bridge.name,bridge)
        shutil.copyfile(HERE.parent/"kon-tiki-trit-activations-20261202"/"activation.hpp",code/"activation.hpp")
        assert sha(src)==V1
        s=one(src.read_text(),'#include "mk61_ai_quantize.hpp"','#include "mk61_ai_quantize.hpp"\n#include "activation.hpp"')
        s=one(s,'header_[2] != 1 ||','(header_[2] != 1 && header_[2] != 2) ||')
        s=one(s,'if (!quantize_int8_group(input + 32 * g,','''const bool trits = header_[2] == 2 && index >= 2 && (index - 2) % 11 >= 8;
        const auto quantize = trits ? quantize_ffn_trits : quantize_int8_group;
        if (!quantize(input + 32 * g,''')
        s=one(s,'if (token >= config_.vocab)','''if (header_[2] == 2 && arithmetic != Arithmetic::INT8) return ModelStatus::FORMAT;
  if (token >= config_.vocab)''')
        src.write_text(s)
    assert sha(src)==V2 and sha(bridge)==BRIDGE, (sha(src),sha(bridge))
    shutil.copyfile(HERE/"cache.hpp",code/"study_cache.hpp")
    s='#include "study_cache.hpp"\n'+src.read_text()
    s=one(s,'const auto attention_started=forward_stamp();','''const auto attention_started=forward_stamp();
    study::trace[position_]=token; study::used=position_+1;
    study::put(layer, position_, k, v, q);''')
    s=one(s,'if (!transfer(cache_, layer_offset','if (!study::kind && !transfer(cache_, layer_offset')
    s=one(s,'return transfer(cache_,offset,out,bytes);','return study::kind ? study::read(offset,out,bytes) : transfer(cache_,offset,out,bytes);')
    if capture:
        s='#include <cstdio>\n'+s
        s=one(s,'      for (unsigned t = 0; t <= position_; ++t) {\n        scores[t] = math::exp',
              '''      static std::FILE *dump=std::fopen("scores.bin","wb");
      if (!dump || std::fwrite(&maximum,4,1,dump)!=1 ||
          std::fwrite(scores,4,position_+1,dump)!=position_+1) return ModelStatus::IO;
      for (unsigned t = 0; t <= position_; ++t) {
        scores[t] = math::exp''')
    s=one(s,'scores[t] = math::exp(math::sub(scores[t],maximum));',
          '''const float delta=math::sub(scores[t],maximum);
        scores[t] = study::degree ? study::poly(layer,h,delta) : math::exp(delta);''')
    if oracle:
        # Header generation in the agent is forced at position 508. The
        # Tang benchmark supplies all header IDs and never reads its head.
        s='''#include <cstdint>
extern "C" {
  std::uint32_t positions[1024][27] = {};
}
''' + s
        s=one(s,'            compute_metrics_.checksum = (compute_metrics_.checksum ^ bits) * 16777619U;',
              '''            if (position_ >= 512) {
              auto *row = positions[position_];
              if (row[2] == 24) { status = ModelStatus::FORMAT; return false; }
              row[3+row[2]++] = at;
              compute_metrics_.checksum = (compute_metrics_.checksum ^ bits) * 16777619U;
            }''')
        s=one(s,'  ++position_;','''  positions[position_][0] = compute_metrics_.checksum;
  positions[position_][1] = output ? best : 0;
  ++position_;''')
    src.write_text(s)
    if vnni:
        # Skip the M0+ software float emulation on x86. Keep FP32 group
        # reductions in their original order with contraction disabled.
        lin=code/'mk61_ai_linear.cpp'
        s='#include <immintrin.h>\n'+lin.read_text()
        s=one(s,'sum = nibble_dot(p, x);','''const auto w=_mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i*)p));
          const auto low=_mm256_and_si256(w,_mm256_set1_epi16(15));
          const auto high=_mm256_slli_epi16(_mm256_srli_epi16(w,4),8);
          const auto a8=_mm256_loadu_si256((const __m256i*)x);
          const auto prod=_mm256_dpbusd_epi32(_mm256_setzero_si256(),_mm256_or_si256(low,high),a8);
          auto r4=_mm_add_epi32(_mm256_castsi256_si128(prod),_mm256_extracti128_si256(prod,1));
          r4=_mm_add_epi32(r4,_mm_srli_si128(r4,8));
          sum=_mm_cvtsi128_si32(_mm_add_epi32(r4,_mm_srli_si128(r4,4)));''')
        s=one(s,'''value = exact_fp32::sum(value, exact_fp32::product(
            half_scaled_q4_dot(sum,scale_bits), b.activation_scales[g]));''',
              '''value += (float(sum) * _cvtsh_ss(scale_bits)) * b.activation_scales[g];''')
        lin.write_text(s)
    b=one(bridge.read_text(),'execution.filter_head=true;', 'execution.share_kv=false;execution.filter_head=true;')
    b+=r'''
extern "C" int run_tokens(const std::uint16_t* ids, unsigned n, unsigned from, float *logits) {
  model->reset();
  if(n>model->config().context || from>n || (n>from && !logits)) return -1;
  for(unsigned i=0;i<n;++i) {
    std::uint16_t top=0;
    float *out=i<from?nullptr:logits+(i-from)*model->config().vocab;
    if(model->forward(ids[i],i>=from,top,nullptr,nullptr,Arithmetic::INT8,out)!=ModelStatus::OK)
      return -2;
  }
  return int(model->config().vocab);
}
'''
    if oracle:
        b+='\nextern "C" const std::uint8_t *read_kv() { return kv.data(); }\n'
        b+='''
extern "C" int compile_tokens(const char *text, unsigned angle, const std::uint16_t *ids,
                              unsigned count, std::uint8_t *out) {
  SpecProtocol spec;
  char prompt[8192];
  if (!spec.prompt(text,angle,prompt,sizeof(prompt)) ||
      !spec.accept(SpecProtocol::WRITE,nullptr)) return 0;
  for (unsigned j=0;j<count;++j) {
    char piece[32]; unsigned n=0;
    if (model->decode(ids[j],piece,sizeof(piece),n)!=ModelStatus::OK ||
        !spec.accept(ids[j],piece)) return 0;
  }
  Program p{};
  if (!spec.ended() || !spec.compile(p) || p.size>105) return 0;
  std::memcpy(out,p.bytes,p.size);
  return int(p.size);
}
'''
    bridge.write_text(b)
    modules='mk61_ai_model mk61_ai_linear mk61_ai_tokenizer mk61_ai_harness mk61_ai_tools mk61_ai_agent mk61_ai_grammar mk61_ai_spec mk61_ai_direct mk61emu_core'.split()
    flags=['-O3','-fPIC','-ffp-contract=off']
    if oracle:
        flags+=['-DMK61_AI_FAST_MATH=1']
    sp.run(['cc',*flags,'-std=c11','-c',code/'mk61_ai_kernels.c','-o','kernels.o'],check=True,cwd=out)
    flags += ['-march=native','-Wl,-z,defs'] if sys.platform=='linux' else ['-mcpu=native']
    sp.run(['c++',*flags,'-std=c++17','-shared','-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0',
            '-Ifirmware','-Ifirmware/code',*[code/(name+'.cpp') for name in modules],
            bridge,'kernels.o','-o','native.so'],check=True,cwd=out)
    print(sha(out/'native.so'))

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("out",type=Path)
    ap.add_argument("--remote",action="store_true")
    ap.add_argument("--vnni",action="store_true",help="Xeon only, recheck archived outputs")
    ap.add_argument("--capture",action="store_true",help="dump the raw scores for the RTL fixture")
    ap.add_argument("--oracle",action="store_true",help="capture position hashes, allowed rows and KV for Tang")
    args=ap.parse_args()
    build(args.out.resolve(),args.remote,args.vnni,args.capture,args.oracle)
