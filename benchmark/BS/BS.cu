#include <cstdio>
#include <cstdlib>
#include <vector>

#include "apis_cu.h"
#include "BS_protocol.h"
#include "cuda_runtime.h"

namespace {
using namespace BS;

bool check_cuda(cudaError_t status, const char *operation) {
  if (status == cudaSuccess) {
    return true;
  }
  std::fprintf(stderr, "CUDA failure while %s: %s\n", operation,
               cudaGetErrorString(status));
  return false;
}

bool send_bytes(int source_x, int source_y, void *data, int64_t bytes,
                const char *what) {
  if (sendMessage(kCoordinatorX, kCoordinatorY, source_x, source_y, data,
                  bytes) != 0) {
    std::fprintf(stderr, "Failed to send %s\n", what);
    return false;
  }
  return true;
}

bool receive_bytes(int destination_x, int destination_y, void *data,
                   int64_t bytes, const char *what) {
  if (receiveMessage(destination_x, destination_y, kCoordinatorX,
                     kCoordinatorY, data, bytes) != 0) {
    std::fprintf(stderr, "Failed to receive %s\n", what);
    return false;
  }
  return true;
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 3) {
    std::fprintf(stderr, "Usage: BS_cu <idX> <idY>\n");
    return EXIT_FAILURE;
  }
  const int gpu_x = std::atoi(argv[1]);
  const int gpu_y = std::atoi(argv[2]);
  uint32_t worker_index = kGpuCount;
  for (uint32_t index = 0; index < kGpuCount; ++index) {
    const Chiplet chiplet = gpu_chiplet(index);
    if (chiplet.x == gpu_x && chiplet.y == gpu_y) {
      worker_index = index;
      break;
    }
  }
  if (worker_index == kGpuCount) {
    std::fprintf(stderr, "Unexpected GPU chiplet (%d,%d)\n", gpu_x, gpu_y);
    return EXIT_FAILURE;
  }

  RequestHeader *device_request = nullptr;
  ResponseHeader *device_response = nullptr;
  uint8_t *device_input = nullptr;
  uint8_t *device_output = nullptr;
  bool success =
      check_cuda(cudaMalloc(&device_request, sizeof(RequestHeader)),
                 "allocating request header") &&
      check_cuda(cudaMalloc(&device_response, sizeof(ResponseHeader)),
                 "allocating response header") &&
      check_cuda(cudaMalloc(&device_input, kMaxPayloadBytes),
                 "allocating input payload") &&
      check_cuda(cudaMalloc(&device_output, kMaxPayloadBytes),
                 "allocating output payload");

  for (int stage_index = 0; stage_index < kStageCount && success;
       ++stage_index) {
    RequestHeader request = {};
    success = receive_bytes(gpu_x, gpu_y, device_request, sizeof(request),
                            "stage request header") &&
              check_cuda(cudaMemcpy(&request, device_request, sizeof(request),
                                    cudaMemcpyDeviceToHost),
                         "copying request header");
    const StageSpec &stage = kStages[stage_index];
    const bool valid_request =
        request.magic == kProtocolMagic &&
        request.version == kProtocolVersion && request.stage_id == stage.id &&
        request.worker_index == worker_index &&
        request.input_bytes == payload_bytes(stage.input_limbs) &&
        request.output_shard_bytes ==
            output_shard_bytes(payload_bytes(stage.output_limbs), worker_index) &&
        request.input_limbs == stage.input_limbs &&
        request.output_limbs == stage.output_limbs &&
        request.input_scale_log2 == stage.input_scale_log2 &&
        request.output_scale_log2 == stage.output_scale_log2 &&
        request.input_slots == stage.input_slots &&
        request.output_slots == stage.output_slots;
    if (!success || !valid_request) {
      std::fprintf(stderr, "Invalid request stage=%u worker=%u expected=%d\n",
                   request.stage_id, request.worker_index, stage_index + 1);
      success = false;
      break;
    }
    const uint32_t parent = broadcast_parent(worker_index);
    const Chiplet origin = tree_broadcast() && parent < kGpuCount
                               ? gpu_chiplet(parent)
                               : Chiplet{kCoordinatorX,kCoordinatorY};
    success = receiveMessage(gpu_x, gpu_y, origin.x, origin.y,
                             device_input, request.input_bytes) == 0;
    std::vector<uint8_t> received(request.input_bytes);
    success = success &&
              check_cuda(cudaMemcpy(received.data(), device_input,
                                    request.input_bytes, cudaMemcpyDeviceToHost),
                         "copying input for checksum verification");
    if (success &&
        checksum_fnv1a(received.data(), received.size()) != request.input_checksum) {
      std::fprintf(stderr, "Input checksum mismatch for stage %s worker=%u\n",
                   stage.name, worker_index);
      success = false;
      break;
    }
    // Headers are delivered first. Every descendant can therefore post its
    // parent receive before any parent forwards, without FIFO backpressure.
    if (tree_broadcast()) {
      for (uint32_t child = 0; child < worker_index && success; ++child) {
        if (broadcast_parent(child) != worker_index) continue;
        const Chiplet destination = gpu_chiplet(child);
        success = sendMessage(destination.x, destination.y, gpu_x, gpu_y,
                               device_input, request.input_bytes) == 0;
      }
    }
    success = success &&
              check_cuda(cudaMemset(device_output,
                                    static_cast<int>(request.stage_id),
                                    request.output_shard_bytes),
                         "filling abstract payload shard");
    const ResponseHeader response = {
        kProtocolMagic,          kProtocolVersion,
        request.stage_id,        worker_index,
        0,                       request.output_shard_bytes,
        request.output_limbs,    request.output_scale_log2,
        request.output_slots,    request.input_checksum};
    success = success &&
              check_cuda(cudaMemcpy(device_response, &response, sizeof(response),
                                    cudaMemcpyHostToDevice),
                         "copying response header") &&
              send_bytes(gpu_x, gpu_y, device_response, sizeof(response),
                         "stage response header") &&
              send_bytes(gpu_x, gpu_y, device_output,
                         request.output_shard_bytes, "output payload shard");
  }

  cudaFree(device_output);
  cudaFree(device_input);
  cudaFree(device_response);
  cudaFree(device_request);
  if (!success) {
    return EXIT_FAILURE;
  }
  std::printf("BS GPU worker=%u complete stages=%d\n",
              worker_index, kStageCount);
  return EXIT_SUCCESS;
}
