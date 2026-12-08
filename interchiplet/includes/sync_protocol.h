
#pragma once

#include <fcntl.h>
#include <sys/file.h>
#include <limits.h>
#include <cerrno>
#include <cstdlib>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <sstream>
#include <map>
#include <cstdlib>
#include <cerrno>

#include "global_define.h"

#define NSINTERCHIPLET_CMD_HEAD "[INTERCMD]"

/// changed by loong at 2026-3-1
#define PAC_PAYLOAD_BIT 512
#define PAC_PAYLOAD_BYTE (PAC_PAYLOAD_BIT / 8)

namespace InterChiplet {
// A simlet may have both a timing process and a Pin data process sharing stdin.
// Each open obtains a distinct flock description, including across local threads.
class SyncRpcGuard {
    int fd_;
public:
    SyncRpcGuard() {
        do { fd_=::open(".interchiplet_rpc.lock",O_CREAT|O_RDWR|O_CLOEXEC,0664); }
        while (fd_<0 && errno==EINTR);
        if (fd_<0) { perror("open sync RPC lock"); std::abort(); }
        int result;
        do { result=::flock(fd_,LOCK_EX); } while (result<0 && errno==EINTR);
        if (result<0) { perror("lock sync RPC"); std::abort(); }
    }
    ~SyncRpcGuard() { ::close(fd_); }
    SyncRpcGuard(const SyncRpcGuard&)=delete;
    SyncRpcGuard& operator=(const SyncRpcGuard&)=delete;
};

inline void emitCommandFrame(const std::string &message) {
    // Start a fresh line even if an unrelated diagnostic printed a partial line.
    std::string frame="\n"+message;
    if (frame.back()!='\n') frame+='\n';
    if (frame.size()>PIPE_BUF) { perror("sync frame exceeds PIPE_BUF"); std::abort(); }
    ssize_t n;
    do { n=::write(STDOUT_FILENO,frame.data(),frame.size()); } while (n<0 && errno==EINTR);
    if (n!=static_cast<ssize_t>(frame.size())) { perror("write sync frame"); std::abort(); }
}


/**
 * @defgroup sync_proto
 * @brief Synchronization protocol interface.
 * @{
 */
/**
 * @brief Return name of file name in a std::string.
 * Return directory related to the directory of main process.
 * @param __src Source address.
 * @param __dst Destiantion address.
 */
inline std::string pipeName(const AddrType &__src, const AddrType &__dst) {
    std::stringstream ss;
    ss << "./buffer" << DIM_X(__src) << "_" << DIM_Y(__src) << "_"
       << DIM_X(__dst) << "_" << DIM_Y(__dst);
    return ss.str();
}

/**
 * @brief Parse command from string.
 * @param __message String of message.
 * @return Structure of synchronization command.
 */
inline SyncCommand parseCmd(const std::string &__message) {
    // Remove command head.
    std::string message;
    if (__message.substr(0, 10) == NSINTERCHIPLET_CMD_HEAD) {
        message = __message.substr(11);
    } else {
        message = __message;
    }

    // Read command from message
    std::stringstream ss(message);
    std::string command;
    ss >> command;

    // Decode command to enumerate.
    SyncCommand cmd;
    cmd.m_type = command == "CYCLE"        ? SC_CYCLE
                 : command == "SEND"       ? SC_SEND
                 : command == "RECEIVE"    ? SC_RECEIVE
                 : command == "BARRIER"    ? SC_BARRIER
                 : command == "LOCK"       ? SC_LOCK
                 : command == "UNLOCK"     ? SC_UNLOCK
                 : command == "LAUNCH"     ? SC_LAUNCH
                 : command == "WAITLAUNCH" ? SC_WAITLAUNCH
                 : command == "READ"       ? SC_READ
                 : command == "WRITE"      ? SC_WRITE
                 : command == "READ_BATCH" ? SC_READ_BATCH
                 : command == "WRITE_BATCH" ? SC_WRITE_BATCH
                 : command == "SYNC"       ? SC_SYNC
                 : command == "RESULT"     ? SC_RESULT
                                           : SC_INVALID;

    if (cmd.m_type==SC_READ_BATCH || cmd.m_type==SC_WRITE_BATCH) {
        long x,y,count;
        if (!(ss>>cmd.m_cycle1>>x>>y>>count) || cmd.m_cycle1<0 || x<0 || y<0 || count<1 || count>64)
            std::abort();
        cmd.m_src={x,y}; cmd.m_dst={-1,-1}; cmd.m_cycle2=0;
        cmd.m_nbytes=0; cmd.m_desc=0; cmd.m_pac_size=0;
        for (long i=0; i<count; ++i) {
            SyncCommand::Peer p;
            if (!(ss>>p.x>>p.y>>p.bytes) || p.x<0 || p.y<0 || p.bytes<=0 || (p.x==x && p.y==y))
                std::abort();
            for (const auto &q:cmd.m_peers) if (p.x==q.x && p.y==q.y) std::abort();
            cmd.m_peers.push_back(p);
        }
        std::string extra; if (ss>>extra) std::abort();
        return cmd;
    }

    // Read cycle.
    if (cmd.m_type == SC_SYNC) {
        ss >> cmd.m_cycle1 >> cmd.m_cycle2;
    } else if (cmd.m_type == SC_CYCLE || cmd.m_type == SC_READ ||
               cmd.m_type == SC_WRITE) {
        ss >> cmd.m_cycle1;
        cmd.m_cycle2 = 0;
    } else {
        cmd.m_cycle1 = 0;
        cmd.m_cycle2 = 0;
    }
    // Read source address.
    if (cmd.m_type == SC_SEND || cmd.m_type == SC_RECEIVE ||
        cmd.m_type == SC_BARRIER || cmd.m_type == SC_LOCK ||
        cmd.m_type == SC_UNLOCK || cmd.m_type == SC_LAUNCH ||
        cmd.m_type == SC_WAITLAUNCH || cmd.m_type == SC_READ ||
        cmd.m_type == SC_WRITE) {
        long src_x, src_y;
        ss >> src_x >> src_y;
        cmd.m_src.push_back(src_x);
        cmd.m_src.push_back(src_y);
    } else {
        cmd.m_src.push_back(-1);
        cmd.m_src.push_back(-1);
    }
    // Read destination address.
    if (cmd.m_type == SC_SEND || cmd.m_type == SC_RECEIVE ||
        cmd.m_type == SC_LAUNCH || cmd.m_type == SC_WAITLAUNCH ||
        cmd.m_type == SC_READ || cmd.m_type == SC_WRITE) {
        long dst_x, dst_y;
        ss >> dst_x >> dst_y;
        cmd.m_dst.push_back(dst_x);
        cmd.m_dst.push_back(dst_y);
    }
    // Read target address.
    else if (cmd.m_type == SC_BARRIER || cmd.m_type == SC_LOCK ||
             cmd.m_type == SC_UNLOCK) {
        long dst_x;
        ss >> dst_x;
        cmd.m_dst.push_back(dst_x);
        cmd.m_dst.push_back(0);
    } else {
        cmd.m_dst.push_back(-1);
        cmd.m_dst.push_back(-1);
    }
    // Read number of bytes and descriptor.
    if (cmd.m_type == SC_READ || cmd.m_type == SC_WRITE) {
        ss >> cmd.m_nbytes >> cmd.m_desc;
        cmd.m_pac_size = cmd.m_nbytes / PAC_PAYLOAD_BYTE +
                     ((cmd.m_nbytes % PAC_PAYLOAD_BYTE) > 0 ? 1 : 0) + 1;
    }
    // Read barrier count.
    else if (cmd.m_type == SC_BARRIER) {
        ss >> cmd.m_nbytes;
        cmd.m_desc = 0;
    } else {
        cmd.m_nbytes = 0;
        cmd.m_desc = 0;
    }

    // Read result
    if (cmd.m_type == SC_RESULT) {
        int res_cnt;
        ss >> res_cnt;
        for (int i = 0; i < res_cnt; i++) {
            std::string item;
            ss >> item;
            cmd.m_res_list.push_back(item);
        }
    } else {
        cmd.m_res_list.clear();
    }

    return cmd;
}

/**
 * @brief Receive command from stdin and parse the message. Used by simulator
 * only.
 * @param __fd_in Input file descriptor.
 * @return Structure of synchronization command.
 */
inline SyncCommand parseCmd(int __fd_in = STDIN_FILENO) {
    // Pipes are byte streams: retain partial lines and extra responses.
    // Pin's tool loader cannot load dynamic C++ TLS relocations. Keep framed
    // input per descriptor. The atomic guard avoids pthread imports, which
    // are also unavailable to the Pin tool loader.
    static unsigned char input_guard = 0;
    while (__atomic_test_and_set(&input_guard, __ATOMIC_ACQUIRE)) {}
    static std::map<int, std::string> buffered;
    std::string &pending = buffered[__fd_in];
    while (pending.find('\n') == std::string::npos) {
        char chunk[1024];
        ssize_t n = read(__fd_in, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            std::cerr << "Synchronization input closed" << std::endl;
            std::abort(); // Shared header is also used by Pin tools built without exceptions.
        }
        pending.append(chunk, static_cast<std::size_t>(n));
    }
    std::size_t end = pending.find('\n');
    std::string message = pending.substr(0, end + 1);
    pending.erase(0, end + 1);
    __atomic_clear(&input_guard, __ATOMIC_RELEASE);
    std::cout << "[RESPONSE]" << message;
    return parseCmd(message);
}

/// modified on 2026-02-23 by loong
/**
 * @brief Dump command to a string for debugging.
 * @param __cmd Structure of synchronization command.
 * @return String of message.
 */
inline std::string dumpCmd(const SyncCommand &__cmd) {
    std::stringstream ss;
    std::string type_str = __cmd.m_type == SC_CYCLE        ? "CYCLE"
                           : __cmd.m_type == SC_SEND       ? "SEND"
                           : __cmd.m_type == SC_RECEIVE    ? "RECEIVE"
                           : __cmd.m_type == SC_BARRIER    ? "BARRIER"
                           : __cmd.m_type == SC_LOCK       ? "LOCK"
                           : __cmd.m_type == SC_UNLOCK     ? "UNLOCK"
                           : __cmd.m_type == SC_LAUNCH     ? "LAUNCH"
                           : __cmd.m_type == SC_WAITLAUNCH ? "WAITLAUNCH"
                           : __cmd.m_type == SC_READ       ? "READ"
                           : __cmd.m_type == SC_WRITE      ? "WRITE"
                           : __cmd.m_type == SC_SYNC       ? "SYNC"
                           : __cmd.m_type == SC_RESULT     ? "RESULT"
                                                           : "INVALID";
    ss << type_str << " command";

    if (__cmd.m_type == SC_SYNC) {
        ss << " at " << static_cast<TimeType>(__cmd.m_cycle1)
           << " cycle with next CYCLE notification at "
           << static_cast<TimeType>(__cmd.m_cycle2) << " cycle";
    }
    // Write cycle
    if (__cmd.m_type == SC_CYCLE || __cmd.m_type == SC_READ ||
        __cmd.m_type == SC_WRITE) {
        ss << " at " << static_cast<TimeType>(__cmd.m_cycle1)
           << " cycle from thread id " << __cmd.m_src_thread_id;
    }
    // Write source address.
    if (__cmd.m_type == SC_SEND || __cmd.m_type == SC_RECEIVE ||
        __cmd.m_type == SC_BARRIER || __cmd.m_type == SC_LOCK ||
        __cmd.m_type == SC_UNLOCK || __cmd.m_type == SC_LAUNCH ||
        __cmd.m_type == SC_WAITLAUNCH || __cmd.m_type == SC_READ ||
        __cmd.m_type == SC_WRITE) {
        ss << " from " << DIM_X(__cmd.m_src) << "," << DIM_Y(__cmd.m_src);
    }
    // Write destination address.
    if (__cmd.m_type == SC_SEND || __cmd.m_type == SC_RECEIVE ||
        __cmd.m_type == SC_LAUNCH || __cmd.m_type == SC_WAITLAUNCH ||
        __cmd.m_type == SC_READ || __cmd.m_type == SC_WRITE) {
        ss << " to " << DIM_X(__cmd.m_dst) << "," << DIM_Y(__cmd.m_dst);
    }
    // Write target address.
    if (__cmd.m_type == SC_BARRIER || __cmd.m_type == SC_LOCK ||
        __cmd.m_type == SC_UNLOCK) {
        ss << " to " << DIM_X(__cmd.m_dst);
    }
    // Write Result.
    if (__cmd.m_type == SC_RESULT) {
        ss << ":";
        for (auto &item : __cmd.m_res_list) {
            ss << " " << item;
        }
    }
    ss << ".";
    return ss.str();
}

/**
 * @brief Send CYCLE command.
 * @param __cycle Cycle to send CYCLE command.
 */
inline void sendCycleCmd(TimeType __cycle) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " CYCLE " << __cycle << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send SEND command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void sendSendCmd(int __src_x, int __src_y, int __dst_x, int __dst_y) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " SEND " << __src_x << " "
              << __src_y << " " << __dst_x << " " << __dst_y << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send RECEIVE command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void sendReceiveCmd(int __src_x, int __src_y, int __dst_x, int __dst_y) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " RECEIVE " << __src_x << " "
              << __src_y << " " << __dst_x << " " << __dst_y << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send BARRIER command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Barrier ID.
 * @param __count Number of items in barrier.
 */
inline void sendBarrierCmd(int __src_x, int __src_y, int __uid, int __count) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " BARRIER " << __src_x << " "
              << __src_y << " " << __uid << " " << __count << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send LOCK command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Barrier ID.
 */
inline void sendLockCmd(int __src_x, int __src_y, int __uid) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " LOCK " << __src_x << " "
              << __src_y << " " << __uid << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send UNLOCK command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Barrier ID.
 */
inline void sendUnlockCmd(int __src_x, int __src_y, int __uid) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " UNLOCK " << __src_x << " "
              << __src_y << " " << __uid << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send LAUNCH command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void sendLaunchCmd(int __src_x, int __src_y, int __dst_x, int __dst_y) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " LAUNCH " << __src_x << " "
              << __src_y << " " << __dst_x << " " << __dst_y << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send WAITLAUNCH command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void sendWaitlaunchCmd(int __src_x, int __src_y, int __dst_x,
                              int __dst_y) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " WAITLAUNCH " << __src_x << " "
              << __src_y << " " << __dst_x << " " << __dst_y << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send READ command.
 * @param __cycle Cycle to send READ command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @param __nbyte Number of bytes to read.
 * @param __desc Synchronization protocol descriptor.
 */
inline void sendReadCmd(TimeType __cycle, int __src_x, int __src_y, int __dst_x,
                        int __dst_y, int __nbyte, long __desc) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " READ " << __cycle << " "
              << __src_x << " " << __src_y << " " << __dst_x << " " << __dst_y
              << " " << __nbyte << " " << __desc << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send WRITE command.
 * @param __cycle Cycle to send WRITE command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @param __nbyte Number of bytes to write.
 * @param __desc Synchronization protocol descriptor.
 */
inline void sendWriteCmd(TimeType __cycle, int __src_x, int __src_y,
                         int __dst_x, int __dst_y, int __nbyte, long __desc) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " WRITE " << __cycle << " "
              << __src_x << " " << __src_y << " " << __dst_x << " " << __dst_y
              << " " << __nbyte << " " << __desc << std::endl;
    emitCommandFrame(frame.str());
}

/// modified on 2026-02-23 by loong
/**
 * @brief Send SYNC command.
 * @param __cycle_resp Cycle to receive SYNC response.
 * @param __cycle_req Cycle to send next CYCLE request.
 */
inline void sendSyncCmd(TimeType __cycle_resp, TimeType __cycle_req) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " SYNC " << __cycle_resp << " "
              << __cycle_req << std::endl;
    emitCommandFrame(frame.str());
}

/// modified on 2026-02-23 by loong
/**
 * @brief Send SYNC command to specified file descriptor.
 * @param __fd File descriptor.
 * @param __cycle_resp Cycle to receive SYNC response.
 * @param __cycle_req Cycle to send next CYCLE request.
 */
inline void sendSyncCmd(int __fd, TimeType __cycle_resp, TimeType __cycle_req) {
    std::stringstream ss;
    ss << NSINTERCHIPLET_CMD_HEAD << " SYNC " << __cycle_resp << " "
       << __cycle_req << std::endl;
    if (write(__fd, ss.str().c_str(), ss.str().size()) < 0) {
        perror("write");
        exit(EXIT_FAILURE);
    };
}

/**
 * @brief Send RESULT command.
 */
inline void sendResultCmd() {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " RESULT " << 0 << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send RESULT command.
 * @param __res_list Result list.
 */
inline void sendResultCmd(const std::vector<std::string> &__res_list) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " RESULT " << __res_list.size();
    for (auto &item : __res_list) {
        frame << " " << item;
    }
    frame << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send RESULT command.
 * @param __res_list Result list.
 */
inline void sendResultCmd(const std::vector<long> &__res_list) {
    std::ostringstream frame;
    frame << NSINTERCHIPLET_CMD_HEAD << " RESULT " << __res_list.size();
    for (auto &item : __res_list) {
        frame << " " << item;
    }
    frame << std::endl;
    emitCommandFrame(frame.str());
}

/**
 * @brief Send RESULT command.
 * @param __fd File descriptor.
 */
inline void sendResultCmd(int __fd) {
    std::stringstream ss;
    ss << NSINTERCHIPLET_CMD_HEAD << " RESULT " << 0 << std::endl;
    if (write(__fd, ss.str().c_str(), ss.str().size()) < 0) {
        perror("write");
        exit(EXIT_FAILURE);
    };
}

/**
 * @brief Send RESULT command.
 * @param __fd File descriptor.
 * @param __res_list Result list.
 */
inline void sendResultCmd(int __fd,
                          const std::vector<std::string> &__res_list) {
    std::stringstream ss;
    ss << NSINTERCHIPLET_CMD_HEAD << " RESULT " << __res_list.size();
    for (auto &item : __res_list) {
        ss << " " << item;
    }
    ss << std::endl;
    if (write(__fd, ss.str().c_str(), ss.str().size()) < 0) {
        perror("write");
        exit(EXIT_FAILURE);
    };
}

/**
 * @brief Send RESULT command.
 * @param __fd File descriptor.
 * @param __res_list Result list.
 */
inline void sendResultCmd(int __fd, const std::vector<long> &__res_list) {
    std::stringstream ss;
    ss << NSINTERCHIPLET_CMD_HEAD << " RESULT " << __res_list.size();
    for (auto &item : __res_list) {
        ss << " " << item;
    }
    ss << std::endl;
    if (write(__fd, ss.str().c_str(), ss.str().size()) < 0) {
        perror("write");
        exit(EXIT_FAILURE);
    };
}

/// modified on 2026-02-23 by loong
/**
 * @brief Send CYCLE command and wait for SYNC command.
 * @param __cycle Cycle to send CYCLE command.
 * @return Cycle to receive SYNC command.
 */
inline SyncCommandResult cycleSync(TimeType __cycle) {
    SyncRpcGuard rpc_guard;
    // Send CYCLE command.
    sendCycleCmd(__cycle);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    // Only handle SYNC message, return cycle to receive SYNC command.
    return resp_cmd.m_type == SC_SYNC
               ? SyncCommandResult{static_cast<TimeType>(resp_cmd.m_cycle1),
                                   static_cast<TimeType>(resp_cmd.m_cycle2)}
               : SyncCommandResult{-1ULL, -1ULL};
}

/**
 * @brief Send SEND command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @return Pipe name.
 */
inline std::string sendSync(int __src_x, int __src_y, int __dst_x,
                            int __dst_y) {
    SyncRpcGuard rpc_guard;
    // Send SEND command.
    sendSendCmd(__src_x, __src_y, __dst_x, __dst_y);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    // Return Pipe name.
    return resp_cmd.m_res_list.empty() ? "" : resp_cmd.m_res_list[0];
}

/**
 * @brief Send RECEIVE command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @return Pipe name.
 */
inline std::string receiveSync(int __src_x, int __src_y, int __dst_x,
                               int __dst_y) {
    SyncRpcGuard rpc_guard;
    // Send RECEIVE command.
    sendReceiveCmd(__src_x, __src_y, __dst_x, __dst_y);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    // Return Pipe name.
    return resp_cmd.m_res_list.empty() ? "" : resp_cmd.m_res_list[0];
}

/**
 * @brief Send LAUNCH command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void launchSync(int __src_x, int __src_y, int __dst_x, int __dst_y) {
    SyncRpcGuard rpc_guard;
    // Send LAUNCH command.
    sendLaunchCmd(__src_x, __src_y, __dst_x, __dst_y);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();

    return;
}

/**
 * @brief Send WAITLAUNCH command and wait for LAUNCH command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 */
inline void waitlaunchSync(int *__src_x, int *__src_y, int __dst_x,
                           int __dst_y) {
    SyncRpcGuard rpc_guard;
    // Send LAUNCH command.
    sendWaitlaunchCmd(*__src_x, *__src_y, __dst_x, __dst_y);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    *__src_x = atoi(resp_cmd.m_res_list[0].c_str());
    *__src_y = atoi(resp_cmd.m_res_list[1].c_str());

    return;
}

/**
 * @brief Send BARRIER command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Barrier ID.
 * @param __count Number of items in barrier.
 */
inline void barrierSync(int __src_x, int __src_y, int __uid, int __count) {
    SyncRpcGuard rpc_guard;
    // Send BARRIER command.
    sendBarrierCmd(__src_x, __src_y, __uid, __count);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();

    return;
}

/**
 * @brief Send UNLOCK command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Mutex ID.
 */
inline void lockSync(int __src_x, int __src_y, int __uid) {
    SyncRpcGuard rpc_guard;
    // Send UNLOCK command.
    sendLockCmd(__src_x, __src_y, __uid);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();

    return;
}

/**
 * @brief Send UNLOCK command and wait for SYNC command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __uid Mutex ID.
 */
inline void unlockSync(int __src_x, int __src_y, int __uid) {
    SyncRpcGuard rpc_guard;
    // Send UNLOCK command.
    sendUnlockCmd(__src_x, __src_y, __uid);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();

    return;
}

/// modified on 2026-02-23 by loong
/**
 * @brief Send READ command and wait for SYNC command.
 * @param __cycle Cycle to send READ command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @param __nbyte Number of bytes to read.
 * @param __desc Synchronization protocol descriptor.
 * @return Cycle to receive SYNC command.
 */
inline SyncCommandResult readSync(TimeType __cycle, int __src_x, int __src_y,
                                  int __dst_x, int __dst_y, int __nbyte,
                                  long __desc) {
    SyncRpcGuard rpc_guard;
    // Send READ command.
    sendReadCmd(__cycle, __src_x, __src_y, __dst_x, __dst_y, __nbyte, __desc);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    // Only handle SYNC message, return cycle to receive SYNC command.
    return resp_cmd.m_type == SC_SYNC
               ? SyncCommandResult{static_cast<TimeType>(resp_cmd.m_cycle1),
                                   static_cast<TimeType>(resp_cmd.m_cycle2)}
               : SyncCommandResult{-1ULL, -1ULL};
}

/**
 * @brief Send WRITE command and wait for SYNC command.
 * @param __cycle Cycle to send WRITE command.
 * @param __src_x Source address in X-axis.
 * @param __src_y Source address in Y-axis.
 * @param __dst_x Destiantion address in X-axis.
 * @param __dst_y Destination address in Y-axis.
 * @param __nbyte Number of bytes to write.
 * @param __desc Synchronization protocol descriptor.
 * @return Cycle to receive SYNC command.
 */
inline SyncCommandResult writeSync(TimeType __cycle, int __src_x, int __src_y,
                                   int __dst_x, int __dst_y, int __nbyte,
                                   long __desc) {
    SyncRpcGuard rpc_guard;
    // Send WRITE command.
    sendWriteCmd(__cycle, __src_x, __src_y, __dst_x, __dst_y, __nbyte, __desc);
    // Read message from stdin.
    SyncCommand resp_cmd = parseCmd();
    // Only handle SYNC message, return cycle to receive SYNC command.
    return resp_cmd.m_type == SC_SYNC
               ? SyncCommandResult{static_cast<TimeType>(resp_cmd.m_cycle1),
                                   static_cast<TimeType>(resp_cmd.m_cycle2)}
               : SyncCommandResult{-1ULL, -1ULL};
}

// /// modified on 2026-02-23 by loong
// /**
//  * @brief Send START command.
//  * @param __cycle_start Cycle to start simulation.
//  * @param __cycle_end Cycle to send next CYCLE request.
//  */
// inline void sendStartCmd(TimeType __cycle_start, TimeType __cycle_end) {
//     std::cout << NSINTERCHIPLET_CMD_HEAD << " START " << __cycle_start << " "
//     << __cycle_end << std::endl;
// }

// /// modified on 2026-02-23 by loong
// /**
//  * @brief Send SYNC command to specified file descriptor.
//  * @param __fd File descriptor.
//  * @param __cycle_resp Cycle to receive SYNC response.
//  * @param __cycle_req Cycle to send next CYCLE request.
//  */
// inline void sendSyncCmd(int __fd, TimeType __cycle_resp, TimeType
// __cycle_req) {
//     std::stringstream ss;
//     ss << NSINTERCHIPLET_CMD_HEAD << " SYNC " << __cycle_resp << " " <<
//     __cycle_req << std::endl; if (write(__fd, ss.str().c_str(),
//     ss.str().size()) < 0) {
//         perror("write");
//         exit(EXIT_FAILURE);
//     };
// }
/**
 * @}
 */
} // namespace InterChiplet
