#pragma once

/**
 * @file zmq_comm.h
 * @brief ZeroMQ communication utilities for distributed chiplet simulation.
 *
 * Provides:
 * - VirtualFdManager: Creates pipe pairs so that cmd_handler can write()
 * responses to a virtual fd; a relay thread reads them and sends via ZMQ.
 * - Serialization helpers for the coordinator ↔ worker protocol.
 * - DataRelayManager: Streams source FIFOs to each machine's always-on inbox.
 */

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>
#include <cstdlib>
#include <iomanip>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <unordered_set>

#include <zmq.hpp>

#include "spdlog/spdlog.h"
#include "pipe_comm.h" // 引入单轮仿真器的 pipe_comm 宏定义

namespace ZmqComm {

// ============================================================================
// Constants
// ============================================================================
static const char MSG_DELIM = '|';

/**
 * @brief Separator between fields in serialized messages.
 */
static const std::string FIELD_SEP = "\x1F";  // Unit separator (ASCII 31)

// ============================================================================
// Serialization helpers
// ============================================================================

/**
 * @brief Encode a command request from worker to coordinator.
 * Format: machine_id FIELD_SEP thread_id FIELD_SEP clock_rate FIELD_SEP cmd_line
 */
inline std::string encodeRequest(int machine_id, int thread_id, double clock_rate,
                                 const std::string& cmd_line) {
    std::ostringstream oss;
    oss << machine_id << FIELD_SEP << thread_id << FIELD_SEP << clock_rate << FIELD_SEP << cmd_line;
    return oss.str();
}

/**
 * @brief Decode a command request.
 */
inline void decodeRequest(const std::string& msg, int& machine_id, int& thread_id,
                          double& clock_rate, std::string& cmd_line) {
    size_t p1 = msg.find(FIELD_SEP);
    size_t p2 = msg.find(FIELD_SEP, p1 + 1);
    size_t p3 = msg.find(FIELD_SEP, p2 + 1);
    machine_id = std::stoi(msg.substr(0, p1));
    thread_id = std::stoi(msg.substr(p1 + 1, p2 - p1 - 1));
    clock_rate = std::stod(msg.substr(p2 + 1, p3 - p2 - 1));
    cmd_line = msg.substr(p3 + 1);
}

/**
 * @brief Encode a command response from coordinator to worker.
 * Format: response_data FIELD_SEP relay_action FIELD_SEP pipe_name FIELD_SEP remote_data_addr
 *         FIELD_SEP is_normal_file
 *
 * relay_action: "" (none), "send_relay", "create_file", "create_fifo"
 */
inline std::string encodeResponse(const std::string& response_data,
                                  const std::string& relay_action = "",
                                  const std::string& pipe_name = "",
                                  const std::string& remote_data_addr = "",
                                  bool is_normal_file = false) {
    std::ostringstream oss;
    oss << response_data << FIELD_SEP << relay_action << FIELD_SEP << pipe_name << FIELD_SEP
        << remote_data_addr << FIELD_SEP << (is_normal_file ? "1" : "0");
    return oss.str();
}

/**
 * @brief Decode a command response.
 */
inline void decodeResponse(const std::string& msg, std::string& response_data,
                           std::string& relay_action, std::string& pipe_name,
                           std::string& remote_data_addr, bool& is_normal_file) {
    size_t p1 = msg.find(FIELD_SEP);
    size_t p2 = msg.find(FIELD_SEP, p1 + 1);
    size_t p3 = msg.find(FIELD_SEP, p2 + 1);
    size_t p4 = msg.find(FIELD_SEP, p3 + 1);
    response_data = msg.substr(0, p1);
    relay_action = msg.substr(p1 + 1, p2 - p1 - 1);
    pipe_name = msg.substr(p2 + 1, p3 - p2 - 1);
    remote_data_addr = msg.substr(p3 + 1, p4 - p3 - 1);
    is_normal_file = (msg.substr(p4 + 1) == "1");
}

// ============================================================================
// VirtualFdManager
// ============================================================================

/**
 * @brief Manages virtual file descriptors for remote processes.
 */
class VirtualFdManager {
   public:
    struct VirtualFd {
        int read_fd;
        int write_fd;
        int machine_id;
        int thread_id;
        std::string zmq_identity;
    };

    VirtualFdManager() {}

    ~VirtualFdManager() {
        for (auto& kv : m_vfds) {
            close(kv.second.read_fd);
            close(kv.second.write_fd);
        }
    }

    int getOrCreate(int machine_id, int thread_id, const std::string& identity) {
        auto key = std::make_pair(machine_id, thread_id);
        auto it = m_vfds.find(key);
        if (it == m_vfds.end()) {
            int pipefd[2];
            if (pipe(pipefd) < 0) {
                perror("pipe (VirtualFdManager)");
                exit(EXIT_FAILURE);
            }
            fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
            VirtualFd vfd = {pipefd[0], pipefd[1], machine_id, thread_id, identity};
            m_vfds[key] = vfd;
            m_read_to_key[pipefd[0]] = key;
        }
        m_vfds[key].zmq_identity = identity;
        return m_vfds[key].write_fd;
    }

    void pollAndRelay(zmq::socket_t& router) {
        char buf[PIPE_COMMON_UNIT_CAPACITY];
        for (auto& kv : m_vfds) {
            VirtualFd& vfd = kv.second;
            ssize_t n = read(vfd.read_fd, buf, sizeof(buf));
            if (n > 0) {
                std::string response_data(buf, n);
                std::string encoded = encodeResponse(response_data);

                zmq::message_t id_msg(vfd.zmq_identity.data(), vfd.zmq_identity.size());
                zmq::message_t empty_msg;
                zmq::message_t data_msg(encoded.data(), encoded.size());
                router.send(id_msg, ZMQ_SNDMORE);
                router.send(empty_msg, ZMQ_SNDMORE);
                router.send(data_msg, 0);
            }
        }
    }

    void sendDirect(zmq::socket_t& router, const std::string& identity,
                    const std::string& encoded_response) {
        zmq::message_t id_msg(identity.data(), identity.size());
        zmq::message_t empty_msg;
        zmq::message_t data_msg(encoded_response.data(), encoded_response.size());
        router.send(id_msg, ZMQ_SNDMORE);
        router.send(empty_msg, ZMQ_SNDMORE);
        router.send(data_msg, 0);
    }

   private:
    std::map<std::pair<int, int>, VirtualFd> m_vfds;
    std::map<int, std::pair<int, int>> m_read_to_key;
};

// ============================================================================
// DataRelayManager
// ============================================================================

/**
 * @brief Manages cross-machine pipe data relay threads.
 */
class DataRelayManager {
   public:
    DataRelayManager() : m_running(true) {}
    ~DataRelayManager() {
        // Children have exited and closed their writers. Drain their remaining
        // FIFO bytes before stopping the always-listening inbound receiver.
        for (auto &thread : m_threads) if (thread.joinable()) thread.join();
        m_running=false;
        if (m_inbox.joinable()) m_inbox.join();
    }

    void startInbox(const std::string &address) {
        m_inbox=std::thread([this,address]() {
            std::map<std::string,int> files;
            try {
                zmq::context_t context(1);
                zmq::socket_t socket(context,zmq::socket_type::pull);
                int timeout=100;
                socket.setsockopt(ZMQ_RCVTIMEO,&timeout,sizeof(timeout));
                socket.bind(address);
                while (m_running) {
                    zmq::message_t name,data;
                    if (!socket.recv(&name,0)) continue;
                    if (!socket.recv(&data,0)) throw std::runtime_error("incomplete relay message");
                    const std::string flow(static_cast<char*>(name.data()),name.size());
                    if (flow.find("./buffer")!=0 || flow.find('/',2)!=std::string::npos)
                        throw std::runtime_error("invalid relay flow name");
                    if (!data.size()) continue; // end of one sender's stream
                    auto it=files.find(flow);
                    if (it==files.end()) {
                        int fd=open((flow+".txt").c_str(),O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC,0664);
                        if (fd<0) throw std::runtime_error("cannot open relay spool");
                        it=files.emplace(flow,fd).first;
                    }
                    size_t done=0;
                    while (done<data.size()) {
                        ssize_t n=::write(it->second,static_cast<const char*>(data.data())+done,data.size()-done);
                        if (n<0 && errno==EINTR) continue;
                        if (n<=0) throw std::runtime_error("relay spool write failed");
                        done+=n;
                    }
                }
                for (auto &file:files) close(file.second);
            } catch(const std::exception &error) {
                spdlog::error("Data inbox failed: {}",error.what());std::_Exit(1);
            }
        });
    }

    void startSendRelay(const std::string &fifo_path,const std::string &flow,
                        const std::string &address,int simulated_delay_ms=0) {
        std::lock_guard<std::mutex> guard(m_mutex);
        if (!m_active.insert(flow).second) return;
        m_threads.emplace_back([this,fifo_path,flow,address,simulated_delay_ms]() {
            try {
                zmq::context_t context(1);
                zmq::socket_t socket(context,zmq::socket_type::push);
                int linger=5000,hwm=10;
                socket.setsockopt(ZMQ_LINGER,&linger,sizeof(linger));
                socket.setsockopt(ZMQ_SNDHWM,&hwm,sizeof(hwm));
                socket.connect(address);
                int fd=open(fifo_path.c_str(),O_RDONLY|O_CLOEXEC);
                if (fd<0) throw std::runtime_error("cannot open source relay FIFO");
                char buffer[PIPE_COMMON_UNIT_CAPACITY];size_t total=0;
                for (;;) {
                    ssize_t n=::read(fd,buffer,sizeof(buffer));
                    if (n<0 && errno==EINTR) continue;
                    if (n<0) throw std::runtime_error("source relay read failed");
                    if (!n) break;
                    if (!total && simulated_delay_ms>0)
                        std::this_thread::sleep_for(std::chrono::milliseconds(simulated_delay_ms));
                    zmq::message_t name(flow.data(),flow.size()),data(buffer,n);
                    socket.send(name,ZMQ_SNDMORE);socket.send(data,0);total+=n;
                }
                close(fd);
                zmq::message_t name(flow.data(),flow.size()),eof;
                socket.send(name,ZMQ_SNDMORE);socket.send(eof,0);
                spdlog::info("SendRelay complete: {} {} bytes",flow,total);
            } catch(const std::exception &error) {
                spdlog::error("SendRelay failed: {}",error.what());std::_Exit(1);
            }
            std::lock_guard<std::mutex> done(m_mutex);m_active.erase(flow);
        });
    }
   private:
    std::atomic<bool> m_running;
    std::mutex m_mutex;
    std::set<std::string> m_active;
    std::thread m_inbox;
    std::vector<std::thread> m_threads;
};

// ============================================================================
// SyncTimeTracker
// ============================================================================

/**
 * @brief Tracks synchronization time overhead for each command round-trip.
 */
class SyncTimeTracker {
   public:
    struct Record {
        int thread_id;
        std::string cmd_type;
        double elapsed_ms;
    };

    void addRecord(int thread_id, const std::string& cmd_type, double elapsed_ms) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_records.push_back({thread_id, cmd_type, elapsed_ms});
    }

    void dump(const std::string& filename) {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::ofstream ofs(filename);
        ofs << "thread_id,cmd_type,elapsed_ms\n";
        for (auto& r : m_records) {
            ofs << r.thread_id << "," << std::quoted(r.cmd_type) << "," << r.elapsed_ms << "\n";
        }
        ofs.close();
        spdlog::info("SyncTimeTracker: dumped {} records to {}", m_records.size(), filename);
    }

   private:
    std::mutex m_mutex;
    std::vector<Record> m_records;
};

}  // namespace ZmqComm