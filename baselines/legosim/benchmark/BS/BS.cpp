#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <vector>

#include "apis_c.h"
#include "BS_protocol.h"

namespace {
using namespace BS;

bool send_bytes(const Chiplet &destination, void *data, int64_t bytes,
                const char *what) {
  if (InterChiplet::sendMessage(destination.x, destination.y, kCoordinatorX,
                                kCoordinatorY, data, bytes) < 0) {
    std::cerr << "Failed to send " << what << std::endl;
    return false;
  }
  return true;
}

bool receive_bytes(const Chiplet &source, void *data, int64_t bytes,
                   const char *what) {
  if (InterChiplet::receiveMessage(kCoordinatorX, kCoordinatorY, source.x,
                                   source.y, data, bytes) < 0) {
    std::cerr << "Failed to receive " << what << std::endl;
    return false;
  }
  return true;
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 3 || std::atoi(argv[1]) != kCoordinatorX ||
      std::atoi(argv[2]) != kCoordinatorY) {
    std::cerr << "Usage: BS_c " << kCoordinatorX << " "
              << kCoordinatorY << std::endl;
    return EXIT_FAILURE;
  }

  std::vector<uint8_t> payload = make_initial_summary();
  uint64_t payload_bytes_tx = 0;
  uint64_t payload_bytes_rx = 0;
  uint64_t header_bytes_tx = 0;
  uint64_t header_bytes_rx = 0;
  uint64_t verified_stages = 0;

  for (const StageSpec &stage : kStages) {
    const uint32_t input_bytes = static_cast<uint32_t>(payload.size());
    const uint32_t output_bytes = payload_bytes(stage.output_limbs);
    if (input_bytes != payload_bytes(stage.input_limbs) ||
        output_bytes > kMaxPayloadBytes) {
      std::cerr << "Invalid partition shape for stage " << stage.name
                << std::endl;
      return EXIT_FAILURE;
    }
    const uint64_t input_checksum =
        checksum_fnv1a(payload.data(), payload.size());

    for (uint32_t worker = 0; worker < kGpuCount; ++worker) {
      const uint32_t shard_bytes = output_shard_bytes(output_bytes, worker);
      RequestHeader request = {
          kProtocolMagic,      kProtocolVersion,
          stage.id,            worker,
          input_bytes,         shard_bytes,
          stage.input_limbs,   stage.output_limbs,
          stage.input_scale_log2,
          stage.output_scale_log2,
          stage.input_slots,   stage.output_slots,
          input_checksum};
      if (!send_bytes(gpu_chiplet(worker), &request, sizeof(request),
                      "stage request header") ||
          (!tree_broadcast() && !send_bytes(gpu_chiplet(worker), payload.data(),
                                            input_bytes, "broadcast input payload"))) {
        return EXIT_FAILURE;
      }
      header_bytes_tx += sizeof(request);
      if (!tree_broadcast() || worker+1==kGpuCount) payload_bytes_tx += input_bytes;
    }

    if (tree_broadcast() &&
        !send_bytes(gpu_chiplet(kGpuCount-1), payload.data(), input_bytes,
                    "tree broadcast root payload")) return EXIT_FAILURE;

    std::vector<uint8_t> expected(output_bytes);
    std::vector<uint8_t> actual(output_bytes);
    abstract_stage_transform(stage.id, expected.data(), output_bytes);
    for (uint32_t worker = 0; worker < kGpuCount; ++worker) {
      ResponseHeader response = {};
      const Chiplet chiplet = gpu_chiplet(worker);
      if (!receive_bytes(chiplet, &response, sizeof(response),
                         "stage response header") ||
          response.magic != kProtocolMagic ||
          response.version != kProtocolVersion || response.stage_id != stage.id ||
          response.worker_index != worker || response.status != 0 ||
          response.output_shard_bytes != output_shard_bytes(output_bytes,
                                                            worker) ||
          response.output_limbs != stage.output_limbs ||
          response.output_scale_log2 != stage.output_scale_log2 ||
          response.output_slots != stage.output_slots ||
          response.input_checksum != input_checksum ||
          !receive_bytes(chiplet,
                         actual.data() + output_shard_offset(output_bytes,
                                                             worker),
                         output_shard_bytes(output_bytes, worker),
                         "output payload shard")) {
        std::cerr << "Invalid response metadata for stage " << stage.name
                  << " worker=" << worker << std::endl;
        return EXIT_FAILURE;
      }
      header_bytes_rx += sizeof(response);
      payload_bytes_rx += output_shard_bytes(output_bytes, worker);
    }

    size_t mismatches = 0;
    for (uint32_t index = 0; index < output_bytes; ++index) {
      mismatches += actual[index] != expected[index];
    }
    if (mismatches != 0) {
      std::cerr << "Stage " << stage.name << " mismatches=" << mismatches
                << std::endl;
      return EXIT_FAILURE;
    }
    ++verified_stages;
    std::cout << "stage=" << stage.name << " id=" << stage.id
              << " broadcast_input_bytes=" << input_bytes
              << " gathered_output_bytes=" << output_bytes
              << " output_shard_bytes=[" << output_shard_bytes(output_bytes, 0)
              << ".."
              << output_shard_bytes(output_bytes, kGpuCount - 1) << "]"
              << " workers=" << kGpuCount << " q_limbs="
              << stage.input_limbs << "->" << stage.output_limbs
              << " input_fnv1a=0x" << std::hex << input_checksum
              << " output_fnv1a=0x"
              << checksum_fnv1a(actual.data(), actual.size()) << std::dec
              << " mismatches=0" << std::endl;
    payload.swap(actual);
  }

  std::cout << "BS ring_dimension=" << kRingDimension
            << " slots=" << kNumSlots << " simulated_GPU_chiplets="
            << kGpuCount << " coordinator=(" << kCoordinatorX << ","
            << kCoordinatorY << ") verified_stages=" << verified_stages << "/"
            << kStageCount << " payload_bytes_tx=" << payload_bytes_tx
            << " payload_bytes_rx=" << payload_bytes_rx
            << " payload_bytes_total=" << payload_bytes_tx + payload_bytes_rx
            << " header_bytes_tx=" << header_bytes_tx
            << " header_bytes_rx=" << header_bytes_rx
            << " messages_tx=" << kStageCount * (kGpuCount + (tree_broadcast() ? 1 : kGpuCount))
            << " messages_rx=" << kStageCount * kGpuCount * 2
            << " final_summary_fnv1a=0x" << std::hex
            << checksum_fnv1a(payload.data(), payload.size()) << std::dec
            << " communication_mismatches=0 real_ckks_crypto=false"
            << " broadcast=" << (tree_broadcast() ? "tree" : "serial")
            << std::endl;
  return EXIT_SUCCESS;
}
