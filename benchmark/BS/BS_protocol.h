#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <build_config.h>

namespace BS {

constexpr uint32_t kProtocolMagic = 0x43424141u;
constexpr uint32_t kProtocolVersion = 1;
constexpr int kGpuCount = CHEDDAR_BOOT_ABSTRACT_GPU_COUNT;
static_assert(kGpuCount > 0, "CHEDDAR_BOOT_ABSTRACT_GPU_COUNT must be positive");

constexpr int square_grid_width(int count,int width=1) {
  return width*width>=count?width:square_grid_width(count,width+1);
}
constexpr int kGpuGridWidth = square_grid_width(kGpuCount);
constexpr int kGpuGridHeight = (kGpuCount + kGpuGridWidth - 1) / kGpuGridWidth;
constexpr int kMeshWidth = kGpuGridWidth + 1;
constexpr int kMeshHeight = kGpuGridHeight + 1;
constexpr int kCoordinatorX = kMeshWidth - 1;
constexpr int kCoordinatorY = kMeshHeight - 1;
#ifdef AE_REPRO
constexpr int kRingDimension = 16384 * AE_LOAD;
#else
constexpr int kRingDimension = 4096;
#endif
constexpr int kNumSlots = kRingDimension / 2;
constexpr int kCiphertextComponents = 2;
constexpr int kWordBytes = 8;
constexpr int kPlaintextSummaryBytes = 32;
constexpr uint32_t kMaxPayloadBytes =
    kRingDimension * kCiphertextComponents * 8 * kWordBytes;
constexpr int kStageCount = 8;

struct Chiplet {
  int x;
  int y;
};

inline Chiplet gpu_chiplet(uint32_t worker_index) {
  return {static_cast<int>(worker_index % kGpuGridWidth),
          static_cast<int>(worker_index / kGpuGridWidth)};
}

// Application-level broadcast on the unchanged Mesh. A strictly larger
// worker index is the parent, so every node reaches the last worker root.
inline bool tree_broadcast() {
  const char *mode = std::getenv("BS_BROADCAST");
  return mode && std::strcmp(mode, "tree") == 0;
}
inline uint32_t broadcast_parent(uint32_t worker) {
  if (worker + 1 == kGpuCount) return kGpuCount;
  const Chiplet source = gpu_chiplet(worker);
  uint32_t parent = worker + 1;
  int shortest = kMeshWidth + kMeshHeight;
  for (uint32_t candidate = worker + 1; candidate < kGpuCount; ++candidate) {
    const Chiplet destination = gpu_chiplet(candidate);
    const int distance = std::abs(source.x-destination.x) + std::abs(source.y-destination.y);
    if (distance < shortest) { shortest = distance; parent = candidate; }
  }
  return parent;
}

enum StageId : uint32_t {
  kEncryptSummary = 1,
  kScaleUp = 2,
  kModUpTrace = 3,
  kCoeffToSlot = 4,
  kEvalMod = 5,
  kSlotToCoeff = 6,
  kRestoreScaleAndSlots = 7,
  kDecryptSummary = 8
};

struct StageSpec {
  uint32_t id;
  const char *name;
  uint32_t input_limbs;
  uint32_t output_limbs;
  uint32_t input_scale_log2;
  uint32_t output_scale_log2;
  uint32_t input_slots;
  uint32_t output_slots;
};

static const StageSpec kStages[kStageCount] = {
    {kEncryptSummary, "EncryptSummary", 0, 4, 0, 40, kNumSlots, kNumSlots},
    {kScaleUp, "ScaleUp", 4, 4, 40, 60, kNumSlots, kNumSlots},
    {kModUpTrace, "ModUpTrace", 4, 8, 60, 60, kNumSlots, kNumSlots},
    {kCoeffToSlot, "CoeffToSlot", 8, 7, 60, 40, kNumSlots, kNumSlots},
    {kEvalMod, "EvalMod", 7, 4, 40, 40, kNumSlots, kNumSlots},
    {kSlotToCoeff, "SlotToCoeff", 4, 3, 40, 40, kNumSlots, kNumSlots},
    {kRestoreScaleAndSlots, "RestoreScaleAndSlots", 3, 4, 40, 40, kNumSlots,
     kNumSlots},
    {kDecryptSummary, "DecryptSummary", 4, 0, 40, 0, kNumSlots, kNumSlots}};

struct __attribute__((packed)) RequestHeader {
  uint32_t magic;
  uint32_t version;
  uint32_t stage_id;
  uint32_t worker_index;
  uint32_t input_bytes;
  uint32_t output_shard_bytes;
  uint32_t input_limbs;
  uint32_t output_limbs;
  uint32_t input_scale_log2;
  uint32_t output_scale_log2;
  uint32_t input_slots;
  uint32_t output_slots;
  uint64_t input_checksum;
};

struct __attribute__((packed)) ResponseHeader {
  uint32_t magic;
  uint32_t version;
  uint32_t stage_id;
  uint32_t worker_index;
  uint32_t status;
  uint32_t output_shard_bytes;
  uint32_t output_limbs;
  uint32_t output_scale_log2;
  uint32_t output_slots;
  uint64_t input_checksum;
};

static_assert(sizeof(RequestHeader) == 56,
              "RequestHeader must have a fixed wire representation");
static_assert(sizeof(ResponseHeader) == 44,
              "ResponseHeader must have a fixed wire representation");

inline uint32_t payload_bytes(uint32_t modulus_limbs) {
  return modulus_limbs == 0
             ? kPlaintextSummaryBytes
             : static_cast<uint32_t>(kRingDimension * kCiphertextComponents *
                                     modulus_limbs * kWordBytes);
}

inline uint32_t output_shard_bytes(uint32_t output_bytes,
                                   uint32_t worker_index) {
  const uint32_t base_bytes = output_bytes / kGpuCount;
  const uint32_t remainder_bytes = output_bytes % kGpuCount;
  return base_bytes + (worker_index < remainder_bytes ? 1 : 0);
}

inline uint32_t output_shard_offset(uint32_t output_bytes,
                                    uint32_t worker_index) {
  const uint32_t base_bytes = output_bytes / kGpuCount;
  const uint32_t remainder_bytes = output_bytes % kGpuCount;
  return worker_index * base_bytes +
         (worker_index < remainder_bytes ? worker_index : remainder_bytes);
}

inline uint64_t checksum_fnv1a(const uint8_t *data, size_t size) {
  uint64_t hash = UINT64_C(14695981039346656037);
  for (size_t index = 0; index < size; ++index) {
    hash ^= data[index];
    hash *= UINT64_C(1099511628211);
  }
  return hash;
}

inline void abstract_stage_transform(uint32_t stage_id, uint8_t *output,
                                     uint32_t output_bytes) {
  for (uint32_t index = 0; index < output_bytes; ++index) {
    output[index] = static_cast<uint8_t>(stage_id);
  }
}

inline std::vector<uint8_t> make_initial_summary() {
  std::vector<uint8_t> summary(kPlaintextSummaryBytes);
  uint32_t state = 0x20261010u;
  for (uint32_t index = 0; index < kPlaintextSummaryBytes; ++index) {
    state = state * 1664525u + 1013904223u;
    summary[index] = static_cast<uint8_t>(state >> 24);
  }
  return summary;
}

}  // namespace BS
