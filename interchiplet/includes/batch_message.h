#pragma once
#define INTERCHIPLET_HAS_BATCH_MESSAGES 1
#include <cstdint>

namespace InterChiplet {
// Independent peer flows issued at one local clock; buffers live until return.
// One batch per calling simlet, with distinct peers and receive buffers.
struct RemoteMessage {
    int64_t x, y;
    void *data;
    int64_t bytes;
};
const int MAX_BATCH_MESSAGES = 64;
}
