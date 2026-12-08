#pragma once
#include "batch_message.h"
#include "sync_protocol.h"

namespace InterChiplet {
inline SyncCommandResult batchSync(TimeType cycle, long x, long y,
                                   const RemoteMessage *messages, int count, bool receive) {
    SyncRpcGuard rpc_guard;
    if (count<1 || count>MAX_BATCH_MESSAGES) std::abort();
    std::ostringstream out;
    out << "[INTERCMD] " << (receive ? "READ_BATCH " : "WRITE_BATCH ")
        << cycle << ' ' << x << ' ' << y << ' ' << count;
    for (int i=0; i<count; ++i)
        out << ' ' << messages[i].x << ' ' << messages[i].y << ' ' << messages[i].bytes;
    out << '\n';
    emitCommandFrame(out.str());
    SyncCommand response=parseCmd();
    if (response.m_type!=SC_SYNC) std::abort();
    return {static_cast<TimeType>(response.m_cycle1),static_cast<TimeType>(response.m_cycle2)};
}
}
