
#include "apis_c.h"

#include "global_define.h"
#include <cerrno>
#include <climits>

namespace InterChiplet {
static bool validBatch(const RemoteMessage *messages, int64_t count, bool receive) {
    if (count < 0 || count > MAX_BATCH_MESSAGES || (count && !messages)) return false;
    for (int64_t i=0; i<count; ++i) {
        const auto &a=messages[i];
        if (a.x<0 || a.y<0 || !a.data || a.bytes<=0 || a.bytes>INT_MAX) return false;
        uintptr_t begin=reinterpret_cast<uintptr_t>(a.data);
        if (begin>UINTPTR_MAX-static_cast<uintptr_t>(a.bytes)) return false;
        for (int64_t j=0; j<i; ++j) {
            const auto &b=messages[j];
            if (a.x==b.x && a.y==b.y) return false;
            uintptr_t other=reinterpret_cast<uintptr_t>(b.data);
            if (receive && begin<other+b.bytes && other<begin+a.bytes) return false;
        }
    }
    return true;
}

static syscall_return_t batchMessage(int64_t x, int64_t y,
                                    const RemoteMessage *messages, int64_t count, bool receive) {
    if (x<0 || y<0 || !validBatch(messages,count,receive)) { errno=EINVAL; return -1; }
    for (int64_t i=0; i<count; ++i)
        if (messages[i].x==x && messages[i].y==y) { errno=EINVAL; return -1; }
    if (!count) return 1;
    return syscall(receive ? SYSCALL_REMOTE_READ_BATCH : SYSCALL_REMOTE_WRITE_BATCH,
                   x,y,messages,count);
}

syscall_return_t sendMessages(int64_t x,int64_t y,const RemoteMessage *m,int64_t n) {
    return batchMessage(x,y,m,n,false);
}
syscall_return_t receiveMessages(int64_t x,int64_t y,const RemoteMessage *m,int64_t n) {
    return batchMessage(x,y,m,n,true);
}

syscall_return_t barrier(int64_t __uid, int64_t __src_x, int64_t __src_y, int64_t __count) {
    int ret_code = syscall(SYSCALL_BARRIER, __uid, __src_x, __src_y, __count);
    return ret_code;
}

syscall_return_t lock(int64_t __uid, int64_t __src_x, int64_t __src_y) {
    int ret_code = syscall(SYSCALL_LOCK, __uid, __src_x, __src_y);
    return ret_code;
}

syscall_return_t unlock(int64_t __uid, int64_t __src_x, int64_t __src_y) {
    int ret_code = syscall(SYSCALL_UNLOCK, __uid, __src_x, __src_y);
    return ret_code;
}

syscall_return_t launch(int64_t __dst_x, int64_t __dst_y, int64_t __src_x,
                                int64_t __src_y) {
    int ret_code = syscall(SYSCALL_LAUNCH, __dst_x, __dst_y, __src_x, __src_y);
    return ret_code;
}

syscall_return_t waitLaunch(int64_t __dst_x, int64_t __dst_y, int64_t* __src_x,
                              int64_t* __src_y) {
    int ret_code = syscall(SYSCALL_WAITLAUNCH, __dst_x, __dst_y, __src_x, __src_y);
    return ret_code;
}

syscall_return_t sendMessage(int64_t __dst_x, int64_t __dst_y, int64_t __src_x, int64_t __src_y,
                             void* __addr, int64_t __nbyte) {
    int ret_code =
        syscall(SYSCALL_REMOTE_WRITE, __dst_x, __dst_y, __src_x, __src_y, __addr, __nbyte);
    return ret_code;
}
syscall_return_t receiveMessage(int64_t __dst_x, int64_t __dst_y, int64_t __src_x, int64_t __src_y,
                                void* __addr, int64_t __nbyte) {
    int ret_code =
        syscall(SYSCALL_REMOTE_READ, __dst_x, __dst_y, __src_x, __src_y, __addr, __nbyte);
    return ret_code;
}
}  // namespace InterChiplet
