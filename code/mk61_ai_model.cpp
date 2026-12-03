#include "mk61_ai_model.hpp"
#include "mk61_ai_math.hpp"
#include "mk61_ai_attention.hpp"
#include "mk61_ai_exact_fp32.hpp"
#include "mk61_ai_kv_stream.hpp"
#include "mk61_ai_kernels.h"
#include "mk61_ai_linear.hpp"
#include "mk61_ai_quantize.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace mk61ai {
#include "mk61_ai_attention.inc"

namespace {
struct FeedForwardActivation {
  float *gate;
  const float *up;
  unsigned count;

  static void run(void *raw) {
    auto &job = *static_cast<FeedForwardActivation *>(raw);
    for (unsigned j = 0; j < job.count; ++j) {
      const float gate = job.gate[j];
      job.gate[j] = math::mul(math::div(gate, math::add(1.0f, math::exp(-gate))),
                              job.up[j]);
    }
  }
};

unsigned row_limit(unsigned requested) {
  return requested==64?64U:requested==28?28U:requested==24?24U:8U;
}
unsigned weight_tile_bytes(unsigned columns,unsigned hidden,unsigned rows) {
  if(rows==64) return 64U*columns*9/16;
  const unsigned elements=rows==28?std::max(8U*columns,28U*hidden):8U*columns;
  return elements*9/16;
}
unsigned lookup_bytes(unsigned columns,bool lut8) {
  // Keep both following DMA tiles at their original alignment.
  return (std::max(16U*columns,lut8?4U*unsigned(sizeof(mk61ai_lut8x32)):0U)+15U)&~15U;
}
std::uint32_t crc(const std::uint8_t *p, unsigned n,
                  std::uint32_t value = ~0U) {
  static constexpr std::uint32_t table[16] = {
      0,          0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
      0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
      0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  while (n--) {
    value ^= *p++;
    value = (value >> 4) ^ table[value & 15];
    value = (value >> 4) ^ table[value & 15];
  }
  return value;
}
bool extent(std::uint32_t offset, std::uint32_t bytes, std::uint32_t size) {
  return offset <= size && bytes <= size - offset;
}
bool transfer(const Memory &m, std::uint32_t offset, void *data, unsigned bytes,
              bool writing = false) {
  if (!extent(offset, bytes, m.size) || (writing ? !m.write : !m.read))
    return false;
  auto *p = static_cast<std::uint8_t *>(data);
  while (bytes) {
    const unsigned n = std::min(bytes, 4096U);
    if (writing ? !m.write(m.context, offset, p, n)
                : !m.read(m.context, offset, p, n))
      return false;
    p += n;
    offset += n;
    bytes -= n;
  }
  return true;
}
float half(std::uint16_t h) {
  const unsigned sign = h >> 15, exponent = (h >> 10) & 31, mantissa = h & 1023;
  if (exponent == 31)
    return mantissa ? NAN : sign ? -INFINITY : INFINITY;
  float value;
  if (exponent) {
    const std::uint32_t bits = ((exponent + 112) << 23) | (mantissa << 13);
    std::memcpy(&value, &bits, 4);
  } else
    value = float(mantissa) * 0x1p-24f;
  return sign ? -value : value;
}
// For finite binary32 values this unsigned order agrees with >, with the
// two zeros explicitly tied. The batch kernels already reject nonfinite rows.
std::uint32_t finite_order(std::uint32_t bits) {
  if (!(bits & 0x7fffffffU)) bits = 0;
  return bits & 0x80000000U ? ~bits : bits ^ 0x80000000U;
}
unsigned code(const std::uint8_t *data, unsigned at, unsigned bits) {
  const unsigned bit = at * bits, shift = bit & 7;
  unsigned value = data[bit >> 3] >> shift;
  if (shift + bits > 8)
    value |= unsigned(data[(bit >> 3) + 1]) << (8 - shift);
  return value & ((1U << bits) - 1);
}
unsigned tensor_code(const std::uint8_t *data, unsigned at, unsigned bits,
                     bool planes) {
  if (!planes)
    return code(data, at, bits);
  const unsigned group = at / 32, quartet = (at % 32) / 4, lane = at % 4;
  unsigned value = 0;
  for (unsigned b = 0; b < bits; ++b) {
    const unsigned index =
        (data[group * bits * 4 + b * 4 + quartet / 2] >> (4 * (quartet % 2))) &
        15;
    value |= ((index >> lane) & 1) << b;
  }
  return value;
}
} // namespace
bool Model::read(std::uint32_t offset, void *out, unsigned n) const {
  return transfer(package_, offset, out, n);
}

#if defined(PICO_ON_DEVICE)
__attribute__((noinline))
#endif
static bool softmax_pair(float *scores, unsigned stride, unsigned length,
    const float (&maximum)[2], float (&sum)[2], const ComputeExecution &execution) {
  if (!execution.submit || !execution.join) return false;
  SoftmaxJob heads[2] = {{scores, length, maximum[0]}, {scores + stride, length, maximum[1]}};
  if (!execution.submit(execution.context, SoftmaxJob::run, &heads[1])) return false;
  SoftmaxJob::run(&heads[0]);
  execution.join(execution.context);
  sum[0] = heads[0].sum;
  sum[1] = heads[1].sum;
  return true;
}
bool Model::tensor(unsigned index, Tensor &t) const {
  if (parameters_) {
    std::memcpy(&t, parameters_ + index * sizeof(Tensor), sizeof(t));
    return true;
  }
  return read(header_[15] + index * 32, &t, sizeof(t));
}
ModelStatus Model::open(Memory package, bool verify) {
  math::initialize();
  package_ = package;
  workspace_ = nullptr;
  clear_parameter_cache();
  bound_ = 0;
  position_ = 0;
  cache_ = {};
  config_ = {};
  if (package.size < 128 || !read(0, header_, 128))
    return ModelStatus::IO;
  if (std::memcmp(header_, "M61AI01\0", 8) || (header_[2] != 1 && header_[2] != 2) ||
      header_[3] != package.size ||
      ~crc(reinterpret_cast<const std::uint8_t *>(header_), 124) != header_[31])
    return ModelStatus::FORMAT;
  std::memcpy(&config_, header_ + 4, 40);
  std::memcpy(&config_.epsilon, header_ + 14, 4);
  const auto &c = config_;
  if (!c.layers || c.layers > 32 || !c.hidden || c.hidden > 512 ||
      c.hidden % 32 || !c.intermediate || c.intermediate > 2048 ||
      c.intermediate % 32 || !c.heads || c.heads > 16 || !c.kv_heads ||
      c.heads % c.kv_heads || !c.head_dim || c.head_dim > 128 ||
      c.head_dim % 2 || c.heads * c.head_dim > 1024 ||
      c.kv_heads * c.head_dim > 1024 || !c.vocab || c.vocab > 65535 ||
      !c.context || c.context > 2048 || c.bos >= c.vocab || c.eos >= c.vocab ||
      !std::isfinite(c.epsilon) || c.epsilon <= 0 || header_[28] != 1)
    return ModelStatus::FORMAT;
  const unsigned counts[] = {
      2 + 11 * c.layers, c.vocab,     header_[18], 256,
      header_[21],       header_[23], header_[25], c.context * c.head_dim};
  const unsigned sizes[] = {32, 8, 12, 2, 24, 12, 12, 4};
  const unsigned indices[] = {15, 16, 17, 19, 20, 22, 24, 26};
  for (unsigned i = 0; i < 8; ++i)
    if (counts[i] > package.size / sizes[i] ||
        !extent(header_[indices[i]], counts[i] * sizes[i], package.size))
      return ModelStatus::FORMAT;
  for (unsigned i = 0; i < 2 + 11 * c.layers; ++i) {
    Tensor t{};
    if (!tensor(i, t))
      return ModelStatus::IO;
    unsigned rows = 1, cols = c.hidden;
    if (i == 0)
      rows = c.vocab;
    else if (i >= 2)
      switch ((i - 2) % 11) {
      case 1:
        rows = c.heads * c.head_dim;
        break;
      case 2:
      case 3:
        rows = c.kv_heads * c.head_dim;
        break;
      case 4:
      case 5:
        cols = c.head_dim;
        break;
      case 6:
        rows = c.hidden;
        cols = c.heads * c.head_dim;
        break;
      case 8:
      case 9:
        rows = c.intermediate;
        break;
      case 10:
        rows = c.hidden;
        cols = c.intermediate;
        break;
      }
    if (t.rows != rows || t.cols != cols || (trit_inputs(i) && t.bits != 4) ||
        !extent(t.data, t.bytes, package.size) ||
        !extent(t.scale, t.scales, package.size))
      return ModelStatus::FORMAT;
    const bool vector =
        i == 1 || (i >= 2 && ((i - 2) % 11 == 0 || (i - 2) % 11 == 4 ||
                              (i - 2) % 11 == 5 || (i - 2) % 11 == 7));
    if (vector ? t.bits != 32 || t.bytes != cols * 4 || t.scales || t.grid
               : (t.bits != 2 && t.bits != 3 && t.bits != 4) || cols % 32 ||
                     t.bytes != rows * cols * t.bits / 8 ||
                     t.scales != rows * cols / 16 ||
                     (t.grid & ~256U) != (t.bits == 4 ? 0U : 1U))
      return ModelStatus::FORMAT;
  }
  if (verify) {
    std::uint8_t buffer[256];
    std::uint32_t value = ~0U;
    for (unsigned offset = 128; offset < package.size;) {
      const unsigned n =
          std::min<unsigned>(unsigned(sizeof(buffer)), package.size - offset);
      if (!read(offset, buffer, n))
        return ModelStatus::IO;
      value = crc(buffer, n, value);
      offset += n;
    }
    if (~value != header_[29])
      return ModelStatus::FORMAT;
  }
  return ModelStatus::OK;
}
std::uint32_t Model::cache_bytes() const {
  return 8 * config_.layers * config_.context * config_.kv_heads *
         config_.head_dim;
}
namespace {
constexpr std::uint32_t kv_file_magic = 0x31564b4dU;
constexpr unsigned kv_header_bytes = 7 * sizeof(std::uint32_t);
unsigned kv_metadata_bytes(unsigned tokens) {
  return (kv_header_bytes + tokens * sizeof(std::uint16_t) + 511U) & ~511U;
}
}
#if defined(PICO_ON_DEVICE)
__attribute__((section(".ai_diagnostic_extension"),noinline))
#endif
std::uint32_t Model::prefix_snapshot_bytes(unsigned count) const {
  if (!count || count >= config_.context)
    return 0;
  return kv_metadata_bytes(count) +
         8 * count * config_.layers * config_.kv_heads * config_.head_dim +
         sizeof(std::uint32_t);
}
#if defined(PICO_ON_DEVICE)
__attribute__((section(".ai_diagnostic_extension"),noinline))
#endif
ModelStatus Model::prefix_snapshot(Memory file, const std::uint16_t *tokens,
                                  unsigned count, std::uint32_t build,
                                  Arithmetic arithmetic, bool save,
                                  bool (*service)(void *), void *context) {
  const unsigned size = prefix_snapshot_bytes(count);
  if (!workspace_ || !tokens || !size || file.size != size ||
      (save ? (!file.write || count > position_) : !file.read))
    return ModelStatus::FORMAT;
  const std::uint32_t header[] = {
      kv_file_magic, build, package_.size, header_[31], header_[29],
      count, std::uint32_t(arithmetic) | (std::uint32_t(execution_.kernel) << 8) |
                 (execution_.lut8 ? 0x10000U : 0)};
  static_assert(sizeof(header) == kv_header_bytes);
  const unsigned token_bytes = count * sizeof(*tokens);
  const unsigned data_offset = kv_metadata_bytes(count);
  if (save) {
    std::memset(workspace_, 0, data_offset);
    std::memcpy(workspace_, header, sizeof(header));
    std::memcpy(workspace_ + sizeof(header), tokens, token_bytes);
    if (!file.write(file.context, 0, workspace_, data_offset))
      return ModelStatus::IO;
  } else {
    if (!file.read(file.context, 0, workspace_, data_offset))
      return ModelStatus::IO;
    if (std::memcmp(workspace_, header, sizeof(header)) ||
        std::memcmp(workspace_ + sizeof(header), tokens, token_bytes))
      return ModelStatus::FORMAT;
    // A late failure must not expose a partly overwritten in-memory prefix.
    position_ = 0;
  }
  const unsigned row_bytes = 8 * config_.kv_heads * config_.head_dim;
  const unsigned kept = count * row_bytes, stride = config_.context * row_bytes;
  unsigned offset = data_offset;
  std::uint32_t checksum = ~0U;
  for (unsigned layer = 0; layer < config_.layers; ++layer) {
    for (unsigned at = 0; at < kept;) {
      const unsigned bytes = std::min(4096U, kept - at);
      if (service && !service(context))
        return ModelStatus::CANCELLED;
      if (save) {
        if (!cache_.read(cache_.context, layer * stride + at, workspace_, bytes) ||
            !file.write(file.context, offset, workspace_, bytes))
          return ModelStatus::IO;
      } else if (!file.read(file.context, offset, workspace_, bytes) ||
                 !cache_.write(cache_.context, layer * stride + at, workspace_, bytes))
        return ModelStatus::IO;
      checksum = crc(workspace_, bytes, checksum);
      offset += bytes;
      at += bytes;
    }
  }
  checksum = ~checksum;
  if (save)
    return file.write(file.context, offset, &checksum, sizeof(checksum))
               ? ModelStatus::OK : ModelStatus::IO;
  std::uint32_t stored;
  if (!file.read(file.context, offset, &stored, sizeof(stored)))
    return ModelStatus::IO;
  if (stored != checksum)
    return ModelStatus::FORMAT;
  position_ = count;
  return ModelStatus::OK;
}
// Loading only: keep this out of the fixed inference instruction stream.
#if defined(PICO_ON_DEVICE)
__attribute__((section(".ai_diagnostic_extension"),noinline))
#endif
ModelStatus Model::repack_lut8(bool (*service)(void*),void* context) {
  if(workspace_ || !package_.write || !config_.layers)return ModelStatus::MEMORY;
  clear_parameter_cache();
  const unsigned count=2+11*config_.layers;
  unsigned end=header_[15]+count*32;
  const unsigned metadata=std::min(std::min(header_[16],header_[17]),
      std::min(std::min(header_[19],header_[20]),std::min(std::min(header_[22],header_[24]),header_[26])));
  bool change=false;
  // Exported tensors are disjoint and precede tokenizer/RoPE data. Check the
  // entire layout before the first write, so aliasing cannot corrupt metadata.
  for(unsigned i=0;i<count;++i) {
    Tensor t{};if(!tensor(i,t))return ModelStatus::IO;
    if(t.data<end || t.data>metadata || t.bytes>metadata-t.data)return ModelStatus::FORMAT;
    end=t.data+t.bytes;
    if(t.scales) {
      if(t.scale<end || t.scale>metadata || t.scales>metadata-t.scale)return ModelStatus::FORMAT;
      end=t.scale+t.scales;
    }
    if(t.bits==4 && bool(t.grid&256)!=(t.cols==128))change=true;
  }
  if(!change)return ModelStatus::OK;
  alignas(4) std::uint8_t block[1024],converted[16];
  for(unsigned i=0;i<count;++i) {
    Tensor t{};if(!tensor(i,t))return ModelStatus::IO;
    if(t.bits!=4 || bool(t.grid&256)==(t.cols==128))continue;
    for(unsigned at=0;at<t.bytes;) {
      if(service && !service(context))return ModelStatus::CANCELLED;
      const unsigned n=std::min<unsigned>(unsigned(sizeof(block)),t.bytes-at);
      if(!read(t.data+at,block,n))return ModelStatus::IO;
      for(unsigned g=0;g<n;g+=16) {
        if(t.cols==128)mk61ai_pack_q4_planes32(block+g,converted);
        else {
          std::memset(converted,0,sizeof(converted));
          for(unsigned j=0;j<32;++j)
            converted[j/2]|=std::uint8_t(tensor_code(block+g,j,4,true)<<(4*(j&1)));
        }
        std::memcpy(block+g,converted,16);
      }
      if(!transfer(package_,t.data+at,block,n,true))return ModelStatus::IO;
      at+=n;
    }
    t.grid=t.cols==128?256:0;
    if(!transfer(package_,header_[15]+i*32,&t,sizeof(t),true))return ModelStatus::IO;
  }
  std::uint32_t checksum=~0U;
  for(unsigned at=128;at<package_.size;) {
    if(service && !service(context))return ModelStatus::CANCELLED;
    const unsigned n=std::min<unsigned>(unsigned(sizeof(block)),package_.size-at);
    if(!read(at,block,n))return ModelStatus::IO;
    checksum=crc(block,n,checksum);at+=n;
  }
  header_[29]=~checksum;
  header_[31]=~crc(reinterpret_cast<const std::uint8_t*>(header_),124);
  return transfer(package_,0,header_,sizeof(header_),true)?ModelStatus::OK:ModelStatus::IO;
}
std::size_t Model::parameter_cache_bytes() const {
  if (!config_.layers) return 0;
  return descriptor_bytes() + rotary_bytes() +
      (config_.hidden + config_.layers * layer_norm_values()) * sizeof(float);
}

ModelStatus Model::cache_parameters(void *storage, std::size_t bytes) {
  clear_parameter_cache();
  if (!parameter_cache_bytes() || !storage || bytes < parameter_cache_bytes() ||
      reinterpret_cast<std::uintptr_t>(storage) % alignof(float))
    return ModelStatus::MEMORY;
  auto *cached = static_cast<std::uint8_t *>(storage);
  if (!read(header_[15], cached, descriptor_bytes())) return ModelStatus::IO;
  auto *weights = cached + descriptor_bytes() + rotary_bytes();
  auto load_norm = [&](unsigned index) {
    Tensor t;
    std::memcpy(&t, cached + index * sizeof(Tensor), sizeof(t));
    if (!read(t.data, weights, t.bytes)) return false;
    weights += t.bytes;
    return true;
  };
  if (!load_norm(1)) return ModelStatus::IO;
  for (unsigned layer = 0; layer < config_.layers; ++layer) {
    const unsigned base = 2 + 11 * layer;
    if (!load_norm(base) || !load_norm(base + 4) || !load_norm(base + 5) ||
        !load_norm(base + 7)) return ModelStatus::IO;
  }
  parameters_ = cached;
  return ModelStatus::OK;
}

std::size_t Model::workspace_bytes() const {
  const auto &c = config_;
  const unsigned columns =
      std::max(std::max(c.hidden, c.intermediate), c.heads * c.head_dim);
  const unsigned floats = 3 * c.hidden + 2 * c.heads * c.head_dim +
                          2 * c.kv_heads * c.head_dim + 2 * c.intermediate +
                          c.context*(execution_.share_kv && c.heads>c.kv_heads?2U:1U);
  const unsigned raw =
      std::max<unsigned>(4 * std::max(c.hidden, c.head_dim), columns * 9 / 16);
  const unsigned rows=row_limit(execution_.tile_rows);
  const unsigned needed =
      4 * floats + raw + columns + 8 * (columns / 32) + lookup_bytes(columns,execution_.lut8) +
      2 * weight_tile_bytes(columns,c.hidden,rows) + rows * sizeof(float) + 16;
  return std::max(needed, 6U * MAX_TEXT);
}
ModelStatus Model::bind(void *workspace, std::size_t n, Memory cache) {
  if (!workspace || reinterpret_cast<std::uintptr_t>(workspace) % 4 ||
      n < workspace_bytes() || cache.size < cache_bytes() || !cache.read ||
      !cache.write)
    return ModelStatus::MEMORY;
  workspace_ = static_cast<std::uint8_t *>(workspace);
  bound_ = n;
  cache_ = cache;
  position_ = 0;
  return ModelStatus::OK;
}
ModelStatus Model::forward(std::uint16_t token, bool output,
                           std::uint16_t &best, bool (*service)(void *),
                           void *context, Arithmetic arithmetic, float *logits,
                           bool (*allowed)(void *, std::uint16_t),
                           void *policy) {
  if (!workspace_ || bound_ < workspace_bytes())
    return ModelStatus::MEMORY;
  if (token >= config_.vocab || (header_[2] == 2 && arithmetic != Arithmetic::INT8))
    return ModelStatus::FORMAT;
  if (position_ >= config_.context)
    return ModelStatus::CONTEXT;
  compute_metrics_ = {};
  // Every exit, including cancellation and I/O/numeric faults, thaws the
  // screen. Per-tile joins below happen before this scope can be left.
  struct Busy {
    ComputeExecution execution;
    ComputeMetrics &metrics;
    std::uint32_t stamp() const {
      return execution.micros?execution.micros(execution.context):0U;
    }
    Busy(ComputeExecution e,ComputeMetrics &m) : execution(e),metrics(m) {
      const auto before=stamp();
      if (execution.busy) execution.busy(execution.context, true);
      metrics.presentation_us+=stamp()-before;
    }
    ~Busy() {
      const auto before=stamp();
      if (execution.busy) execution.busy(execution.context, false);
      metrics.presentation_us+=stamp()-before;
    }
  } busy(execution_,compute_metrics_);
  auto forward_stamp = [&]() {
    return execution_.micros ? execution_.micros(execution_.context) : 0U;
  };
  const auto layers_started = forward_stamp();
  const auto &c = config_;
  const unsigned qn = c.heads * c.head_dim, kn = c.kv_heads * c.head_dim;
  float *cursor = reinterpret_cast<float *>(workspace_);
  auto take = [&](unsigned n) {
    float *p = cursor;
    cursor += n;
    return p;
  };
  float *x = take(c.hidden), *n = take(c.hidden), *q = take(qn), *k = take(kn),
        *v = take(kn), *a = take(qn), *o = take(c.hidden),
        *gate = take(c.intermediate), *up = take(c.intermediate),
        *scores = take(c.context*(execution_.share_kv && c.heads>c.kv_heads?2U:1U));
  auto *raw = reinterpret_cast<std::uint8_t *>(cursor);
  const unsigned columns =
      std::max(std::max(c.hidden, c.intermediate), c.heads * c.head_dim);
  const unsigned raw_bytes =
      std::max<unsigned>(4 * std::max(c.hidden, c.head_dim), columns * 9 / 16);
  auto *quant = reinterpret_cast<std::int8_t *>(raw + raw_bytes);
  auto *activation_scales = reinterpret_cast<float *>(
      (reinterpret_cast<std::uintptr_t>(quant + columns) + 3) &
      ~std::uintptr_t(3));
  auto *input_sums = activation_scales + columns / 32;
  auto *lookup = input_sums + columns / 32;
  const unsigned scratch_bytes = lookup_bytes(columns, execution_.lut8);
  auto *tile = reinterpret_cast<std::uint8_t *>(lookup) + scratch_bytes;
  const unsigned tile_rows = row_limit(execution_.tile_rows);
  const unsigned tile_bytes = weight_tile_bytes(columns,c.hidden,tile_rows);
  auto *tile_output = reinterpret_cast<float *>(tile + 2 * tile_bytes);
  ModelStatus status = ModelStatus::OK;
  auto alive = [&]() {
    bool proceed=true;
    if(service) {
      const auto before=forward_stamp();
      proceed=service(context);
      compute_metrics_.service_us+=forward_stamp()-before;
      ++compute_metrics_.service_calls;
    }
    if (!proceed) {
      status = ModelStatus::CANCELLED;
      return false;
    }
    return true;
  };
  auto record_value = [&](float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    compute_metrics_.checksum = (compute_metrics_.checksum ^ bits) * 16777619U;
  };
  auto row = [&](const Tensor &t, unsigned r) -> bool {
    const unsigned bytes = t.cols * t.bits / 8, scales = t.cols / 16;
    if (!read(t.data + r * bytes, raw, bytes) ||
        !read(t.scale + r * scales, raw + bytes, scales)) {
      status = ModelStatus::IO;
      return false;
    }
    return true;
  };
  auto weight = [&](const Tensor &t, unsigned j) -> float {
    const unsigned at = t.cols * t.bits / 8 + 2 * (j / 32);
    const float scale =
        half(std::uint16_t(raw[at]) | (std::uint16_t(raw[at + 1]) << 8));
    const unsigned u = tensor_code(raw, j, t.bits, (t.grid & 256) != 0);
    return ((t.grid & 1)
                ? (float(u) * (2.0f / float((1U << t.bits) - 1)) - 1.0f)
                : float(int(u) - 8)) *
           scale;
  };
  const float *prepared_input=nullptr;
  unsigned prepared_columns=0;
  bool lut8_ready=false;
  auto linear = [&](unsigned index, const float *input, float *dest,
                    bool head,bool reuse=false) -> bool {
    Tensor t{};
    if (!tensor(index, t)) {
      status = ModelStatus::IO;
      return false;
    }
    const bool integer =
        arithmetic == Arithmetic::INT8 || arithmetic == Arithmetic::LUT_INT8;
    const bool tables = arithmetic == Arithmetic::LUT_INT8 ||
                        arithmetic == Arithmetic::LUT_FLOAT32;
    const bool use_lut8=execution_.lut8 && arithmetic==Arithmetic::INT8 &&
        execution_.kernel!=LinearKernel::REFERENCE && t.bits==4 && t.grid==256 && t.cols==128;
    const bool prepare=!execution_.reuse_activations || !reuse ||
        prepared_input!=input || prepared_columns!=t.cols;
    if(integer || tables) {
      if(prepare) ++compute_metrics_.activation_preparations;
      else ++compute_metrics_.activation_reuses;
    }
    if (integer && prepare) {
      lut8_ready=false;
      const auto quantize = trit_inputs(index) ? quantize_trit_group : quantize_int8_group;
      for (unsigned g = 0; g < t.cols / 32; ++g) {
        // Keep the exact group sums separate from the shared LUT storage.
        auto &sum = reinterpret_cast<std::int32_t *>(input_sums)[g];
        if (!quantize(input + 32 * g, activation_scales[g], quant + 32 * g, sum)) {
          status = ModelStatus::NUMERIC;
          return false;
        }
      }
    }
    if(use_lut8) {
      if(lut8_ready) ++compute_metrics_.lut8_reuses;
      else {
        auto* exact=reinterpret_cast<mk61ai_lut8x32*>(lookup);
        for(unsigned g=0;g<4;++g)mk61ai_prepare_lut8x32(quant+32*g,exact+g);
        lut8_ready=true;++compute_metrics_.lut8_preparations;
      }
    }
    if (tables && prepare) {
      for (unsigned g = 0; g < t.cols / 32; ++g) {
        float total = 0;
        for (unsigned quartet = 0; quartet < 8; ++quartet) {
          const unsigned start = g * 32 + quartet * 4;
          const unsigned at = (g * 8 + quartet) * 16;
          if (integer) {
            auto *table = reinterpret_cast<std::int16_t *>(lookup) + at;
            table[0] = 0;
            for (unsigned lane = 0; lane < 4; ++lane)
              for (unsigned mask = 0; mask < (1U << lane); ++mask)
                table[mask + (1U << lane)] =
                    std::int16_t(table[mask] + quant[start + lane]);
            total += float(table[15]);
          } else {
            float *table = lookup + at;
            table[0] = 0;
            for (unsigned lane = 0; lane < 4; ++lane)
              for (unsigned mask = 0; mask < (1U << lane); ++mask)
                table[mask + (1U << lane)] = table[mask] + input[start + lane];
            total += table[15];
          }
        }
        input_sums[g] = total;
      }
    }
    prepared_input=input;prepared_columns=t.cols;
    float maximum = -FLT_MAX;
    best = 0;
    if (execution_.kernel != LinearKernel::REFERENCE) {
      // Narrow matrices fit more rows in the same two weight buffers.
      // Keep sparse head tiles bounded to16 disjoint read spans.
      unsigned capacity=std::min<unsigned>(tile_rows,tile_bytes/(t.cols*9/16));
      // Even row counts keep the128/384-column scale spans16-byte aligned.
      if(tile_rows==28) capacity&=~1U;
      const bool sparse = head && execution_.filter_head && allowed && !logits;
      const unsigned TILE = sparse ? std::min(8U, capacity) : capacity;
      const unsigned bytes = t.cols * t.bits / 8, scales = t.cols / 16;
      auto kernel = execution_.kernel == LinearKernel::SRAM
                        ? linear_batch_sram : linear_batch_flash;
      if(use_lut8)kernel=execution_.kernel==LinearKernel::SRAM?
          linear_batch_lut8_sram:linear_batch_lut8_flash;
      struct Tile {
        explicit Tile(std::uint8_t *buffer) : data(buffer) {}
        std::uint8_t *data;
        unsigned count = 0;
        unsigned first = 0;
        std::uint16_t indices[8]; // Only a sparse classifier uses explicit indices.
      } tiles[]{Tile(tile), Tile(tile + tile_bytes)};
      // No service, tokenizer, KV or other PSRAM access is made while the
      // read is outstanding. Destruction drains even numeric/cancel exits.
      struct Pending {
        Memory memory;
        bool active = false;
        bool finish() {
          if (!active) return true;
          active = false;
          return memory.read_finish(memory.context);
        }
        ~Pending() { finish(); }
      } pending{package_};
      const bool prefetch = execution_.prefetch && package_.read_begin && package_.read_finish;
      auto stamp = [&]() { return execution_.micros ? execution_.micros(execution_.context) : 0U; };
      auto finish_read = [&]() {
        if (!pending.active) return true;
        const auto started = stamp();
        const bool complete = pending.finish();
        compute_metrics_.wait_us += stamp() - started;
        if (!complete) status = ModelStatus::IO;
        return complete;
      };
      const bool publish_logits = head && (allowed || logits);
      LinearBatch shape{};
      shape.arithmetic = arithmetic;
      shape.columns = t.cols; shape.bits = t.bits; shape.grid = t.grid;
      shape.input = input; shape.quant = quant;
      shape.activation_scales = activation_scales;
      shape.input_sums = input_sums; shape.lookup = lookup;
      shape.quant_sums = arithmetic==Arithmetic::INT8?
          reinterpret_cast<const std::int32_t*>(input_sums):nullptr;
      unsigned remote_capacity = 0;
      if (!use_lut8 && execution_.remote_prepare && execution_.remote_submit && execution_.remote_join) {
        const auto started = stamp();
        remote_capacity = std::min(2U, execution_.remote_prepare(execution_.context, &shape));
        compute_metrics_.remote_prepare_us += stamp() - started;
      }
      unsigned r = 0;
      auto load = [&](Tile &target, bool asynchronous) {
        target.count = 0;
        if (r == t.rows) return true;
        if (!alive()) return false;
        if (!sparse) {
          target.first = r;
          target.count = std::min<unsigned>(TILE, t.rows - r);
          r += target.count;
        } else {
          for (; r < t.rows && target.count < TILE; ++r) {
            if (!allowed(policy, std::uint16_t(r))) {
              ++compute_metrics_.skipped_rows;
              // A completely masked vocabulary still services Esc/USB.
              if ((r & 31U) == 31 && !alive()) return false;
              continue;
            }
            target.indices[target.count++] = std::uint16_t(r);
          }
        }
        if (!target.count) return true;
        auto *tile_scales = target.data + target.count * bytes;
        block_io::ReadSpan spans[16];
        unsigned span_count = 2;
        if (!sparse) {
          spans[0] = {t.data + target.first * bytes, target.data, target.count * bytes};
          spans[1] = {t.scale + target.first * scales, tile_scales, target.count * scales};
        } else {
          span_count = 0;
          for (unsigned part = 0; part < 2; ++part) {
            const unsigned stride = part ? scales : bytes;
            for (unsigned start = 0; start < target.count;) {
              unsigned end = start + 1;
              while (end < target.count && target.indices[end] == target.indices[end - 1] + 1) ++end;
              spans[span_count++] = {
                  (part ? t.scale : t.data) + unsigned(target.indices[start]) * stride,
                  (part ? tile_scales : target.data) + start * stride,
                  (end - start) * stride};
              start = end;
            }
          }
        }
        const auto read_started = stamp();
        if (asynchronous) {
          // open() validated the whole weight and scale tensors. Each span
          // above is contained in one of those ranges.
          if (package_.read_begin(package_.context, spans, span_count)) {
            pending.active = true;
            ++compute_metrics_.prefetches;
            compute_metrics_.prefetched_bytes += target.count * (bytes + scales);
            compute_metrics_.read_us += stamp() - read_started;
            return true;
          }
        }
        for (unsigned i = 0; i < span_count; ++i) {
          const auto &span = spans[i];
          if (!read(span.offset, span.destination, span.bytes)) {
            status = ModelStatus::IO;
            return false;
          }
        }
        compute_metrics_.read_us += stamp() - read_started;
        return true;
      };
      unsigned current = 0;
      // The previous floating comparison initialized the winner at -FLT_MAX.
      std::uint32_t best_order = finite_order(0xff7fffffU);
      if (!load(tiles[current], false)) return false;
      while (tiles[current].count) {
        auto &active = tiles[current];
        auto &next = tiles[current ^ 1];
        // Both cores use only active.data and the immutable LUT. DMA owns
        // next.data and a persistent driver command list until the join.
        if (prefetch && !load(next, true)) return false;
        const unsigned count = active.count;
        const auto matmul_started = stamp();
        LinearBatch first{};
        first.arithmetic = arithmetic;
        first.columns = t.cols;first.bits = t.bits;first.grid = t.grid;
        first.rows = count;first.input = input;first.quant = quant;
        first.activation_scales = activation_scales;
        first.input_sums = input_sums;first.lookup = lookup;
        first.quant_sums = arithmetic==Arithmetic::INT8?
            reinterpret_cast<const std::int32_t*>(input_sums):nullptr;
        first.weights = active.data;first.scales = active.data + active.count * bytes;
        first.output = tile_output;
        LinearBatch third = first;
        bool remote = false;
        if (remote_capacity && count > 2) {
          third.rows = std::min(remote_capacity, count - 2);
          const unsigned local = count - third.rows;
          third.weights += local * bytes; third.scales += local * scales;
          third.output += local;
          const auto started = stamp();
          remote = execution_.remote_submit(execution_.context, &third);
          compute_metrics_.remote_submit_us += stamp() - started;
          if (remote) {
            first.rows = local;
            ++compute_metrics_.remote_jobs;
            compute_metrics_.remote_rows += third.rows;
          }
        }
        const unsigned local_count = first.rows;
        LinearBatch second = first;
        bool submitted = false;
        if (local_count > 1 && execution_.submit && execution_.join) {
          const unsigned local = (local_count + 1) / 2;
          second.rows = local_count - local;
          second.weights += local * bytes;second.scales += local * scales;
          second.output += local;
          submitted = execution_.submit(execution_.context, kernel, &second);
          if (submitted) {
            first.rows = local;
            ++compute_metrics_.worker_jobs;
            compute_metrics_.worker_rows += second.rows;
          }
        }
        kernel(&first);
        // Join even if local computation failed: the descriptor and shared
        // LUT must remain alive until core 1 has published completion.
        if (submitted) execution_.join(execution_.context);
        if (remote) {
          const auto started = stamp();
          const bool complete = execution_.remote_join(execution_.context);
          compute_metrics_.remote_wait_us += stamp() - started;
          if (!complete) {
            ++compute_metrics_.remote_fallbacks;
            // A failed backend has drained its job; recompute the exact rows
            // locally before using any output or recycling the tile.
            kernel(&third);
          }
        }
        compute_metrics_.matmul_us += stamp() - matmul_started;
        if (first.status != ModelStatus::OK ||
            (submitted && second.status != ModelStatus::OK) ||
            (remote && third.status != ModelStatus::OK)) {
          status = first.status != ModelStatus::OK ? first.status :
                   submitted && second.status != ModelStatus::OK ? second.status : third.status;
          finish_read();
          return false;
        }
        // Policy callbacks can read PSRAM. Also drain DMA before writing
        // caller-owned logits so a failed read does not publish this tile.
        if (publish_logits && !finish_read()) return false;
        compute_metrics_.rows += count;
        if(use_lut8)compute_metrics_.lut8_rows+=count;
        if (head) {
          for (unsigned j = 0; j < count; ++j) {
            const unsigned at = sparse ? active.indices[j] : active.first + j;
            const float value = tile_output[j];
            std::uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            compute_metrics_.checksum = (compute_metrics_.checksum ^ bits) * 16777619U;
            if (logits) logits[at] = value;
            const auto order = finite_order(bits);
            if (order > best_order && (!allowed || allowed(policy, std::uint16_t(at)))) {
              best_order = order;
              best = std::uint16_t(at);
            }
          }
        } else {
          auto *output = dest + active.first;
          for (unsigned j = 0; j < count; ++j) {
            const float value = tile_output[j];
            record_value(value);
            output[j] = value;
          }
        }
        // The next DMA writes a different tile. Hashing, greedy selection
        // and copying into the workspace can use the current results now.
        if (!finish_read()) return false;
        if (!prefetch && !load(next, false)) return false;
        current ^= 1;
      }
      if (head && best_order == finite_order(0xff7fffffU)) {
        status = ModelStatus::FORMAT;
        return false;
      }
      return true;
    }
    for (unsigned r = 0; r < t.rows; ++r) {
      if ((r & 7U) == 0 && !alive())
        return false;
      if (!row(t, r))
        return false;
      ++compute_metrics_.rows;
      float value = 0;
      if (arithmetic == Arithmetic::FLOAT32)
        for (unsigned g = 0; g < t.cols / 32; ++g) {
          const unsigned at = t.cols * t.bits / 8 + 2 * g;
          const float scale =
              half(std::uint16_t(raw[at]) | (std::uint16_t(raw[at + 1]) << 8));
          for (unsigned j = 0; j < 32; ++j) {
            const unsigned u =
                tensor_code(raw, g * 32 + j, t.bits, (t.grid & 256) != 0);
            const float coefficient =
                (t.grid & 1)
                    ? float(u) * (2.0f / float((1U << t.bits) - 1)) - 1.0f
                    : float(int(u) - 8);
            value += input[g * 32 + j] * (coefficient * scale);
          }
        }
      else if (!tables)
        for (unsigned g = 0; g < t.cols / 32; ++g) {
          std::int32_t sum = 0;
          for (unsigned j = 0; j < 32; ++j) {
            const int u =
                int(tensor_code(raw, g * 32 + j, t.bits, (t.grid & 256) != 0));
            sum += ((t.grid & 1) ? 2 * u - int((1U << t.bits) - 1) : u - 8) *
                   int(quant[g * 32 + j]);
          }
          const unsigned at = t.cols * t.bits / 8 + 2 * g;
          float scale =
              half(std::uint16_t(raw[at]) | (std::uint16_t(raw[at + 1]) << 8));
          if (t.grid & 1)
            scale /= float((1U << t.bits) - 1);
          value += float(sum) * scale * activation_scales[g];
        }
      else
        for (unsigned g = 0; g < t.cols / 32; ++g) {
          std::uint8_t converted[16];
          const std::uint8_t *indices = raw + g * t.bits * 4;
          if (!(t.grid & 256)) {
            if (t.bits == 4)
              mk61ai_pack_q4_planes32(indices, converted);
            else if (t.bits == 2)
              mk61ai_pack_q2_planes32(indices, converted);
            else {
              std::memset(converted, 0, 12);
              for (unsigned bit = 0; bit < 3; ++bit)
                for (unsigned quartet = 0; quartet < 8; ++quartet) {
                  unsigned index = 0;
                  for (unsigned lane = 0; lane < 4; ++lane)
                    index |= ((code(indices, quartet * 4 + lane, 3) >> bit) & 1)
                             << lane;
                  converted[bit * 4 + quartet / 2] |=
                      std::uint8_t(index << (4 * (quartet % 2)));
                }
            }
            indices = converted;
          }
          float weighted = 0;
          std::int32_t weighted_integer = 0;
          for (unsigned bit = 0; bit < t.bits; ++bit) {
            float sum = 0;
            std::int32_t isum = 0;
            for (unsigned quartet = 0; quartet < 8; ++quartet) {
              const unsigned index = (indices[bit * 4 + quartet / 2] >>
                                      (4 * (quartet % 2))) &
                                     15,
                             at = (g * 8 + quartet) * 16 + index;
              if (integer)
                isum += reinterpret_cast<const std::int16_t *>(lookup)[at];
              else
                sum += lookup[at];
            }
            if (integer)
              weighted_integer += isum * int(1U << bit);
            else
              weighted += sum * float(1U << bit);
          }
          const unsigned at = t.cols * t.bits / 8 + 2 * g;
          const float scale =
              half(std::uint16_t(raw[at]) | (std::uint16_t(raw[at + 1]) << 8));
          if (integer) {
            const std::int32_t sum =
                (t.grid & 1) ? 2 * weighted_integer -
                                   int((1U << t.bits) - 1) * int(input_sums[g])
                             : weighted_integer - 8 * int(input_sums[g]);
            value +=
                float(sum) *
                ((t.grid & 1) ? scale / float((1U << t.bits) - 1) : scale) *
                activation_scales[g];
          } else
            value +=
                ((t.grid & 1) ? weighted * (2.0f / float((1U << t.bits) - 1)) -
                                    input_sums[g]
                              : weighted - 8.0f * input_sums[g]) *
                scale;
        }
      if (!std::isfinite(value)) {
        status = ModelStatus::NUMERIC;
        return false;
      }
      record_value(value);
      if (head) {
        if (logits)
          logits[r] = value;
        if (value > maximum &&
            (!allowed || allowed(policy, std::uint16_t(r)))) {
          maximum = value;
          best = std::uint16_t(r);
        }
      } else
        dest[r] = value;
    }
    if (head && maximum == -FLT_MAX) {
      status = ModelStatus::FORMAT;
      return false;
    }
    return true;
  };
  const auto *cached_norms = parameters_ ? reinterpret_cast<const float *>(
      parameters_ + descriptor_bytes() + rotary_bytes()) : nullptr;
  auto normalize = [&](unsigned index, const float *cached, const float *input,
                       float *dest, unsigned groups, unsigned width) -> bool {
    const float *weights = cached;
    if (!weights) {
      Tensor t{};
      if (!tensor(index, t) || !read(t.data, raw, width * 4)) {
        status = ModelStatus::IO;
        return false;
      }
      weights = reinterpret_cast<const float *>(raw);
    }
    for (unsigned g = 0; g < groups; ++g) {
      float sum = 0;
      for (unsigned j = 0; j < width; ++j) {
        const float value = input[g * width + j];
        sum = math::add(sum,math::mul(value,value));
      }
      const float factor = math::div(1.0f,math::sqrt(math::add(math::div(sum,float(width)),c.epsilon)));
      if (!std::isfinite(factor)) {
        status = ModelStatus::NUMERIC;
        return false;
      }
      for (unsigned j = 0; j < width; ++j)
        dest[g * width + j] = math::mul(math::mul(input[g * width + j],factor),weights[j]);
    }
    return true;
  };
  Tensor embedding{};
  if (!tensor(0, embedding) || !row(embedding, token))
    return status == ModelStatus::OK ? ModelStatus::IO : status;
  for (unsigned j = 0; j < c.hidden; ++j)
    x[j] = weight(embedding, j);
  for (unsigned layer = 0; layer < c.layers; ++layer) {
    const unsigned base = 2 + 11 * layer;
    const auto *norms = cached_norms ? cached_norms + c.hidden + layer * layer_norm_values() : nullptr;
    if (!normalize(base, norms, x, n, 1, c.hidden) || !linear(base + 1, n, q, false) ||
        !linear(base + 2, n, k, false,true) || !linear(base + 3, n, v, false,true) ||
        !normalize(base + 4, norms ? norms + c.hidden : nullptr, q, q, c.heads, c.head_dim) ||
        !normalize(base + 5, norms ? norms + c.hidden + c.head_dim : nullptr, k, k, c.kv_heads, c.head_dim))
      return status;
    auto *rotary_bytes = parameters_ ? parameters_ + descriptor_bytes() : raw;
    if ((!parameters_ || layer == 0) &&
        !read(header_[26] + position_ * c.head_dim * 4, rotary_bytes, c.head_dim * 4))
      return ModelStatus::IO;
    const auto *rotary = reinterpret_cast<const float *>(rotary_bytes);
    for (unsigned which = 0; which < 2; ++which) {
      float *values = which ? k : q;
      const unsigned heads = which ? c.kv_heads : c.heads;
      for (unsigned h = 0; h < heads; ++h)
        for (unsigned j = 0; j < c.head_dim / 2; ++j) {
          float &left = values[h * c.head_dim + j];
          float &right = values[h * c.head_dim + j + c.head_dim / 2];
          const float old = left, cosine = rotary[2 * j],
                      sine = rotary[2 * j + 1];
          left = math::sub(math::mul(old,cosine),math::mul(right,sine));
          right = math::add(math::mul(right,cosine),math::mul(old,sine));
        }
    }
    const auto attention_started=forward_stamp();
    const unsigned layer_offset = layer * c.context * kn * 8;
    // K and V are adjacent in the workspace and in PSRAM. Send one write
    // so the PIO/DMA writer can keep its current packet configuration.
    if (!transfer(cache_, layer_offset + position_ * kn * 8, k, kn * 8, true))
      return ModelStatus::IO;
    const float attention_scale = math::div(1.0f,math::sqrt(float(c.head_dim)));
    auto read_attention=[&](unsigned offset,float *out,unsigned bytes) {
      compute_metrics_.attention_read_bytes+=bytes;
      ++compute_metrics_.attention_read_transactions;
      return transfer(cache_,offset,out,bytes);
    };
    if(!execution_.share_kv || c.heads==c.kv_heads) {
    for (unsigned h = 0; h < c.heads; ++h) {
      float maximum = -FLT_MAX, sum = 0;
      const unsigned kh = h / (c.heads / c.kv_heads);
      for (unsigned t = 0; t <= position_; ++t) {
        if ((t & 31U) == 0 && !alive())
          return status;
        if (!read_attention(layer_offset + t * kn * 8 + kh * c.head_dim * 4,
                      k, c.head_dim * 4))
          return ModelStatus::IO;
        float dot = 0;
        for (unsigned j = 0; j < c.head_dim; ++j)
          dot += q[h * c.head_dim + j] * k[j];
        scores[t] = dot * attention_scale;
        maximum = std::max(maximum, scores[t]);
      }
      for (unsigned t = 0; t <= position_; ++t) {
        scores[t] = math::exp(math::sub(scores[t],maximum));
        sum += scores[t];
      }
      if (!std::isfinite(sum) || sum <= 0)
        return ModelStatus::NUMERIC;
      std::fill(a + h * c.head_dim, a + (h + 1) * c.head_dim, 0.0f);
      for (unsigned t = 0; t <= position_; ++t) {
        if (!read_attention(
                      layer_offset + t * kn * 8 + kn * 4 + kh * c.head_dim * 4,
                      v, c.head_dim * 4))
          return ModelStatus::IO;
        const float factor = scores[t] / sum;
        for (unsigned j = 0; j < c.head_dim; ++j)
          a[h * c.head_dim + j] += factor * v[j];
      }
    }
    } else {
      const unsigned queries=c.heads/c.kv_heads;
      const unsigned width = c.head_dim * sizeof(float), step = kn * 8;
      KVStream stream{cache_, lookup, std::min(2048U, columns * 16), compute_metrics_, execution_.batch_kv};
      if (execution_.overlap_kv && position_ >= 127 && stream.enabled &&
          cache_.read_begin && cache_.read_finish && scratch_bytes >= 2 * stream.capacity)
        stream.alternate = lookup + stream.capacity / sizeof(float);
      auto prefetch = [&](unsigned offset, unsigned remaining) {
        const auto started = forward_stamp();
        stream.prefetch(offset, width, step, remaining);
        compute_metrics_.attention_io_us += forward_stamp() - started;
      };
      auto wait = [&]() {
        const auto started = forward_stamp();
        const bool ok = stream.wait();
        compute_metrics_.attention_io_us += forward_stamp() - started;
        return ok;
      };
      for(unsigned kh=0;kh<c.kv_heads;++kh) for(unsigned first=0;first<queries;first+=2) {
        const unsigned lanes=std::min<unsigned>(2,queries-first);
        float maximum[2]={-FLT_MAX,-FLT_MAX},sum[2]={0,0};
        for(unsigned t=0;t<=position_;) {
          if(!alive()) return status;
          const unsigned offset=layer_offset+t*kn*8+kh*c.head_dim*4;
          const auto io_started=forward_stamp();
          const unsigned remaining = position_ + 1 - t;
          const float *keys=stream.read(offset,width,step,remaining);
          compute_metrics_.attention_io_us+=forward_stamp()-io_started;
          if(!keys) return ModelStatus::IO;
          const unsigned rows=stream.rows;
          if (stream.alternate && remaining - rows > 1) prefetch(offset, remaining);
          AttentionBatch jobs[2];
          for(unsigned lane=0;lane<lanes;++lane) {
            const unsigned h=kh*queries+first+lane;
            jobs[lane]={q+h*c.head_dim,keys,nullptr,scores+lane*c.context+t,rows,c.head_dim,attention_scale,0};
          }
          attention_pair(jobs,lanes,execution_,compute_metrics_);
          for(unsigned row=0;row<rows;++row) for(unsigned lane=0;lane<lanes;++lane)
            maximum[lane]=std::max(maximum[lane],scores[lane*c.context+t+row]);
          if (stream.staged_rows && !wait()) return ModelStatus::IO;
          t+=rows;
        }
        const bool separate_cores = lanes == 2 && position_ >= 127 && execution_.parallel_softmax &&
            softmax_pair(scores, c.context, position_ + 1, maximum, sum, execution_);
        if (separate_cores) ++compute_metrics_.softmax_worker_jobs;
        for(unsigned lane=0;lane<lanes;++lane) {
          if (!separate_cores) {
            for(unsigned t=0;t<=position_;++t) {
              float &score=scores[lane*c.context+t];
              score=math::exp(math::sub(score,maximum[lane]));sum[lane]=math::add(sum[lane],score);
            }
          }
          if(!std::isfinite(sum[lane]) || sum[lane]<=0) return ModelStatus::NUMERIC;
          const unsigned h=kh*queries+first+lane;
          std::fill(a+h*c.head_dim,a+(h+1)*c.head_dim,0.0f);
        }
        for(unsigned t=0;t<=position_;) {
          if(!alive()) return status;
          const unsigned offset=layer_offset+t*kn*8+kn*4+kh*c.head_dim*4;
          const auto io_started=forward_stamp();
          const unsigned remaining = position_ + 1 - t;
          const float *values=stream.read(offset,width,step,remaining);
          compute_metrics_.attention_io_us+=forward_stamp()-io_started;
          if(!values) return ModelStatus::IO;
          const unsigned rows=stream.rows;
          if (stream.alternate && remaining - rows > 1) prefetch(offset, remaining);
          AttentionBatch jobs[2];
          for(unsigned lane=0;lane<lanes;++lane) {
            const unsigned h=kh*queries+first+lane;
            jobs[lane]={nullptr,values,scores+lane*c.context+t,a+h*c.head_dim,rows,c.head_dim,0,sum[lane]};
          }
          attention_pair(jobs,lanes,execution_,compute_metrics_);
          if (stream.staged_rows && !wait()) return ModelStatus::IO;
          t+=rows;
        }
      }
    }
    compute_metrics_.attention_us+=forward_stamp()-attention_started;
    if (!linear(base + 6, a, o, false))
      return status;
    for (unsigned j = 0; j < c.hidden; ++j)
      x[j] = math::add(x[j],o[j]);
    if (!normalize(base + 7, norms ? norms + c.hidden + 2 * c.head_dim : nullptr, x, n, 1, c.hidden) ||
        !linear(base + 8, n, gate, false) || !linear(base + 9, n, up, false,true))
      return status;
    // Both projections are complete. Each half writes only its gate slice,
    // and the down projection can quantize it once both halves have finished.
    const unsigned split = c.intermediate / 2;
    FeedForwardActivation first{gate, up, c.intermediate};
    FeedForwardActivation second{gate + split, up + split, c.intermediate - split};
    const bool submitted = execution_.submit && execution_.join &&
        execution_.submit(execution_.context, FeedForwardActivation::run, &second);
    if (submitted) first.count = split;
    FeedForwardActivation::run(&first);
    if (submitted) execution_.join(execution_.context);
    if (!linear(base + 10, gate, o, false))
      return status;
    for (unsigned j = 0; j < c.hidden; ++j)
      x[j] = math::add(x[j],o[j]);
  }
  const auto classifier_started = forward_stamp();
  compute_metrics_.layers_us = classifier_started - layers_started;
  if (output &&
      (!normalize(1, cached_norms, x, n, 1, c.hidden) || !linear(0, n, nullptr, true)))
    return status;
  if (output) compute_metrics_.classifier_us = forward_stamp() - classifier_started;
  ++position_;
  return ModelStatus::OK;
}
#include "mk61_ai_prefill.inc"

const char *model_status_text(ModelStatus s) {
  static const char *const names[] = {"OK",
                                      "model I/O error",
                                      "invalid model package",
                                      "not enough memory",
                                      "text too long",
                                      "context exhausted",
                                      "cancelled",
                                      "non-finite model result"};
  return names[unsigned(s) < 8 ? unsigned(s) : 2];
}
} // namespace mk61ai
