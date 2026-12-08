#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <set>
#include <thread>
#include <vector>

#include <zmq.hpp>

#include "cmd_handler.h"
#include "cmdline_options.h"
#include "distributed_config.h"
#include "spdlog/spdlog.h"
#include "zmq_comm.h"

// =============================================================================
// Global state
// =============================================================================

static std::string g_role;
static int g_machine_id = -1;
static DistBenchmarkConfig* g_dist_config = nullptr;

static SyncStruct* g_sync_struct = nullptr;
static ZmqComm::VirtualFdManager* g_vfd_mgr = nullptr;
static zmq::context_t* g_zmq_ctx = nullptr;
static zmq::socket_t* g_zmq_router = nullptr;
static std::atomic<bool> g_coordinator_running(false);

static zmq::context_t* g_worker_ctx = nullptr;
static std::string g_coordinator_addr;

static ZmqComm::DataRelayManager* g_data_relay = nullptr;
static ZmqComm::SyncTimeTracker* g_sync_tracker = nullptr;
static std::atomic<bool> g_all_started(false);

static std::set<std::string> g_worker_pipes;
static std::mutex g_worker_pipe_mutex;
static std::atomic<int> g_child_failures(0);

static void cleanup_buffer_text_files() {
    glob_t matches;
    memset(&matches, 0, sizeof(matches));
    if (glob("./buffer*.txt", 0, NULL, &matches) == 0) {
        for (std::size_t i = 0; i < matches.gl_pathc; ++i) {
            remove(matches.gl_pathv[i]);
        }
    }
    globfree(&matches);
}

// =============================================================================
// Process structure
// =============================================================================

class DistProcessStruct {
   public:
    DistProcessStruct(const DistProcessConfig& __config)
        : m_command(__config.m_command), m_args(__config.m_args), m_log_file(__config.m_log_file),
          m_to_stdout(__config.m_to_stdout), m_clock_rate(__config.m_clock_rate),
          m_pre_copy(__config.m_pre_copy), m_machine_id(__config.m_machine_id),
          m_chiplet_x(__config.m_chiplet_x), m_chiplet_y(__config.m_chiplet_y),
          m_is_noi(__config.is_noi), m_is_shared_mem(__config.is_shared_mem),
          m_unfinished_line(), m_thread_id(), m_pid(-1), m_pid2(-1), m_sync_struct(nullptr) {}

   public:
    std::string m_command;
    std::vector<std::string> m_args;
    std::string m_log_file;
    bool m_to_stdout;
    double m_clock_rate;
    std::string m_pre_copy;
    int m_machine_id;
    int m_chiplet_x;
    int m_chiplet_y;
    bool m_is_noi;
    bool m_is_shared_mem;

    std::string m_unfinished_line;

    int m_phase;
    int m_thread;

    pthread_t m_thread_id;
    int m_pid;
    int m_pid2;

    SyncStruct* m_sync_struct;
};

// =============================================================================
// Coordinator thread
// =============================================================================

static void coordinator_handle_remote_cmd(const std::string& identity, int machine_id,
                                          int thread_id, double clock_rate,
                                          const std::string& cmd_line) {
    if (cmd_line == "[INTERCMD] EXIT") {
        pthread_mutex_lock(&g_sync_struct->m_mutex);
        g_sync_struct->m_cycle_struct.exitThread(thread_id, g_sync_struct);
        pthread_mutex_unlock(&g_sync_struct->m_mutex);
        std::string encoded = ZmqComm::encodeResponse("__EXIT_ACK__");
        g_vfd_mgr->sendDirect(*g_zmq_router, identity, encoded);
        return;
    }

    int virtual_fd = g_vfd_mgr->getOrCreate(machine_id, thread_id, identity);

    InterChiplet::SyncCommand cmd = InterChiplet::parseCmd(cmd_line);
    cmd.m_stdin_fd = virtual_fd;
    cmd.m_clock_rate = clock_rate;
    cmd.m_cycle1 = cmd.m_cycle1 / clock_rate;

    pthread_mutex_lock(&g_sync_struct->m_mutex);
    cmd.m_src_thread_id = thread_id; 

    if (cmd.m_type == InterChiplet::SC_BARRIER || cmd.m_type == InterChiplet::SC_SEND ||
        cmd.m_type == InterChiplet::SC_LOCK || cmd.m_type == InterChiplet::SC_UNLOCK ||
        cmd.m_type == InterChiplet::SC_LAUNCH) {
        InterChiplet::SyncCommand write_cmd = cmd;
        if (cmd.m_type == InterChiplet::SC_BARRIER) {
            write_cmd.m_desc |= InterChiplet::SPD_BARRIER;
            write_cmd.m_desc |= write_cmd.m_nbytes;
        } else if (cmd.m_type == InterChiplet::SC_LOCK) {
            write_cmd.m_desc |= InterChiplet::SPD_LOCK;
        } else if (cmd.m_type == InterChiplet::SC_UNLOCK) {
            write_cmd.m_desc |= InterChiplet::SPD_UNLOCK;
        } else if (cmd.m_type == InterChiplet::SC_LAUNCH) {
            write_cmd.m_desc |= InterChiplet::SPD_LAUNCH;
        }
    } 

    // ======== 核心：手动拦截跨机的 SEND / RECEIVE 并处理 ========
    if (cmd.m_type == InterChiplet::SC_SEND || cmd.m_type == InterChiplet::SC_RECEIVE) {
        bool is_normal_file = false;

        // 与 handle_pipe_cmd 完全一致的指令配对与线程冻结逻辑
        if (cmd.m_type == InterChiplet::SC_SEND) {
            if (g_sync_struct->m_comm_struct.hasMatchReceive(cmd)) {
                g_sync_struct->m_comm_struct.popMatchReceive(cmd);
                spdlog::debug("{} pair with RECEIVE command.", InterChiplet::dumpCmd(cmd));
            } else {
                g_sync_struct->m_comm_struct.insertSend(cmd);
                is_normal_file = true;
                spdlog::debug("{} register SEND command.", InterChiplet::dumpCmd(cmd));
            }
        } else if (cmd.m_type == InterChiplet::SC_RECEIVE) {
            if (g_sync_struct->m_comm_struct.hasMatchSend(cmd)) {
                g_sync_struct->m_comm_struct.popMatchSend(cmd);
                is_normal_file = true;
                spdlog::debug("{} pair with SEND command.", InterChiplet::dumpCmd(cmd));
            } else {
                g_sync_struct->m_comm_struct.insertReceive(cmd);
                spdlog::debug("{} register RECEIVE command.", InterChiplet::dumpCmd(cmd));
                g_sync_struct->m_cycle_struct.freeze(cmd.m_src_thread_id);
                spdlog::debug("Freeze simulation thread {} in pipe handler.", cmd.m_src_thread_id);
                g_sync_struct->m_cycle_struct.update(cmd.m_src_thread_id, -1.0, g_sync_struct);
            }
        }

        std::string pipe_name = InterChiplet::pipeName(cmd.m_src, cmd.m_dst);
        // Relay 永远使用 FIFO 名字（不带 .txt）
        std::string relay_pipe_name = pipe_name;

        int src_machine = g_dist_config->getMachineForChiplet(DIM_X(cmd.m_src), DIM_Y(cmd.m_src));
        int dst_machine = g_dist_config->getMachineForChiplet(DIM_X(cmd.m_dst), DIM_Y(cmd.m_dst));
        bool cross_machine = (src_machine >= 0 && dst_machine >= 0 && src_machine != dst_machine);

        const std::string local_path=relay_pipe_name+((cross_machine ? cmd.m_type==InterChiplet::SC_RECEIVE : is_normal_file) ? ".txt" : "");
        g_sync_struct->m_pipe_struct.insert(local_path);
        const std::string response="[INTERCMD] RESULT 1 ../"+local_path+"\n";
        const std::string action=cross_machine && cmd.m_type==InterChiplet::SC_SEND ? "send_relay" :
            local_path.size()>=4 && local_path.substr(local_path.size()-4)==".txt" ? "create_file" : "create_fifo";
        const std::string address=cross_machine ? g_dist_config->getMachine(dst_machine).dataAddr() : "";
        g_vfd_mgr->sendDirect(*g_zmq_router,identity,ZmqComm::encodeResponse(response,action,local_path,address,is_normal_file));
        pthread_mutex_unlock(&g_sync_struct->m_mutex);
        return; // 处理完毕，跳过单机版逻辑
    }

    switch (cmd.m_type) {
        case InterChiplet::SC_CYCLE:
            handle_cycle_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_BARRIER:
            handle_barrier_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_LOCK:
            handle_lock_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_UNLOCK:
            handle_unlock_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_LAUNCH:
            handle_launch_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_WAITLAUNCH:
            handle_waitlaunch_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_READ:
            handle_read_cmd(cmd, g_sync_struct); break;
        case InterChiplet::SC_WRITE:
            handle_write_cmd(cmd, g_sync_struct); break;
        default:
            break;
    }

    pthread_mutex_unlock(&g_sync_struct->m_mutex);
}

static void* coordinator_event_loop(void* arg) {
    spdlog::info("Coordinator event loop started.");

    while (g_coordinator_running) {
        zmq_pollitem_t items[] = {{static_cast<void*>(*g_zmq_router), 0, ZMQ_POLLIN, 0}};
        int rc = zmq_poll(items, 1, 10); 

        if (rc > 0 && (items[0].revents & ZMQ_POLLIN)) {
            zmq::message_t identity_msg, empty_msg, payload_msg;
            auto r1 = g_zmq_router->recv(&identity_msg, 0);
            auto r2 = g_zmq_router->recv(&empty_msg, 0);
            auto r3 = g_zmq_router->recv(&payload_msg, 0);

            if (r1 && r3) {
                std::string identity(static_cast<char*>(identity_msg.data()), identity_msg.size());
                std::string payload(static_cast<char*>(payload_msg.data()), payload_msg.size());

                int machine_id, thread_id;
                double clock_rate;
                std::string cmd_line;
                ZmqComm::decodeRequest(payload, machine_id, thread_id, clock_rate, cmd_line);

                coordinator_handle_remote_cmd(identity, machine_id, thread_id, clock_rate, cmd_line);
            }
        }
        g_vfd_mgr->pollAndRelay(*g_zmq_router);
    }
    spdlog::info("Coordinator event loop stopped.");
    return nullptr;
}

// =============================================================================
// parse_command for local processes (on coordinator machine)
// =============================================================================

static void parse_command_local(char* __pipe_buf, DistProcessStruct* __proc_struct, int __stdin_fd) {
    std::string line = std::string(__pipe_buf);
    std::vector<std::string> lines;

    int start_idx = 0;
    for (std::size_t i = 0; i < line.size(); i++) {
        if (line[i] == '\n') {
            lines.push_back(line.substr(start_idx, i + 1 - start_idx));
            start_idx = i + 1;
        }
    }
    if (start_idx < line.size()) {
        lines.push_back(line.substr(start_idx, line.size() - start_idx));
    }

    if (!__proc_struct->m_unfinished_line.empty()) {
        lines[0] = __proc_struct->m_unfinished_line + lines[0];
        __proc_struct->m_unfinished_line = "";
    }
    if (lines.back().find('\n') == std::string::npos) {
        __proc_struct->m_unfinished_line = lines.back();
        lines.pop_back();
    }

    for (const std::string& l : lines) {
        if (l.substr(0, 10) == "[INTERCMD]") {
            InterChiplet::SyncCommand cmd = InterChiplet::parseCmd(l);
            cmd.m_stdin_fd = __stdin_fd;
            cmd.m_clock_rate = __proc_struct->m_clock_rate;
            cmd.m_cycle1 = cmd.m_cycle1 / __proc_struct->m_clock_rate;

            const auto service_start = std::chrono::steady_clock::now();
            pthread_mutex_lock(&g_sync_struct->m_mutex);

            if (cmd.m_type == InterChiplet::SC_BARRIER || cmd.m_type == InterChiplet::SC_SEND ||
                cmd.m_type == InterChiplet::SC_LOCK || cmd.m_type == InterChiplet::SC_UNLOCK ||
                cmd.m_type == InterChiplet::SC_LAUNCH) {
                InterChiplet::SyncCommand write_cmd = cmd;
                if (cmd.m_type == InterChiplet::SC_BARRIER) {
                    write_cmd.m_desc |= InterChiplet::SPD_BARRIER;
                    write_cmd.m_desc |= write_cmd.m_nbytes;

                } else if (cmd.m_type == InterChiplet::SC_LOCK) {
                    write_cmd.m_desc |= InterChiplet::SPD_LOCK;
                } else if (cmd.m_type == InterChiplet::SC_UNLOCK) {
                    write_cmd.m_desc |= InterChiplet::SPD_UNLOCK;
                } else if (cmd.m_type == InterChiplet::SC_LAUNCH) {
                    write_cmd.m_desc |= InterChiplet::SPD_LAUNCH;
                }
            }

            cmd.m_src_thread_id = __proc_struct->m_thread;

            if (cmd.m_type == InterChiplet::SC_SEND || cmd.m_type == InterChiplet::SC_RECEIVE) {
                int src_machine = g_dist_config->getMachineForChiplet(DIM_X(cmd.m_src), DIM_Y(cmd.m_src));
                int dst_machine = g_dist_config->getMachineForChiplet(DIM_X(cmd.m_dst), DIM_Y(cmd.m_dst));
                bool cross_machine = (src_machine >= 0 && dst_machine >= 0 && src_machine != dst_machine);

                if (cross_machine) {
                    bool is_normal_file = false;

                    // 匹配与冻结机制
                    if (cmd.m_type == InterChiplet::SC_SEND) {
                        if (g_sync_struct->m_comm_struct.hasMatchReceive(cmd)) {
                            g_sync_struct->m_comm_struct.popMatchReceive(cmd);
                            spdlog::debug("{} pair with RECEIVE command.", InterChiplet::dumpCmd(cmd));
                        } else {
                            g_sync_struct->m_comm_struct.insertSend(cmd);
                            is_normal_file = true;
                            spdlog::debug("{} register SEND command.", InterChiplet::dumpCmd(cmd));
                        }
                    } else if (cmd.m_type == InterChiplet::SC_RECEIVE) {
                        if (g_sync_struct->m_comm_struct.hasMatchSend(cmd)) {
                            g_sync_struct->m_comm_struct.popMatchSend(cmd);
                            is_normal_file = true;
                            spdlog::debug("{} pair with SEND command.", InterChiplet::dumpCmd(cmd));
                        } else {
                            g_sync_struct->m_comm_struct.insertReceive(cmd);
                            spdlog::debug("{} register RECEIVE command.", InterChiplet::dumpCmd(cmd));
                            g_sync_struct->m_cycle_struct.freeze(cmd.m_src_thread_id);
                            spdlog::debug("Freeze simulation thread {} in pipe handler.", cmd.m_src_thread_id);
                            g_sync_struct->m_cycle_struct.update(cmd.m_src_thread_id, -1.0, g_sync_struct);
                        }
                    }

                    std::string pipe_name = InterChiplet::pipeName(cmd.m_src, cmd.m_dst);
                    // Relay 永远使用 FIFO 名字
                    std::string relay_pipe_name = pipe_name;

                    const bool sender=cmd.m_type==InterChiplet::SC_SEND;
                    const std::string local_path=relay_pipe_name+(sender ? "" : ".txt");
                    if (sender) {
                        if (mkfifo(local_path.c_str(),0664)<0 && errno!=EEXIST) { perror("relay FIFO");std::_Exit(1); }
                    } else {
                        int fd=open(local_path.c_str(),O_WRONLY|O_CREAT|O_CLOEXEC,0664);
                        if (fd<0) { perror("relay spool");std::_Exit(1); }close(fd);
                    }
                    g_sync_struct->m_pipe_struct.insert(local_path);
                    if (sender) g_data_relay->startSendRelay(local_path,relay_pipe_name,
                        g_dist_config->getMachine(dst_machine).dataAddr(),g_dist_config->getDelayMs(g_machine_id,dst_machine));
                    InterChiplet::sendResultCmd(__stdin_fd,{"../"+local_path});

                    pthread_mutex_unlock(&g_sync_struct->m_mutex);
                    g_sync_tracker->addRecord(cmd.m_src_thread_id,InterChiplet::dumpCmd(cmd),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-service_start).count());
                    continue; // 跨机逻辑处理完毕，继续下一行解析，跳过 switch 的单机派发
                }
            }

            switch (cmd.m_type) {
                case InterChiplet::SC_CYCLE:
                    handle_cycle_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_BARRIER:
                    handle_barrier_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_SEND:
                case InterChiplet::SC_RECEIVE:
                    handle_pipe_cmd(cmd, g_sync_struct); break; // 没被 cross_machine 拦截说明是纯单机，正常执行
                case InterChiplet::SC_LOCK:
                    handle_lock_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_UNLOCK:
                    handle_unlock_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_LAUNCH:
                    handle_launch_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_WAITLAUNCH:
                    handle_waitlaunch_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_READ:
                    handle_read_cmd(cmd, g_sync_struct); break;
                case InterChiplet::SC_WRITE:
                    handle_write_cmd(cmd, g_sync_struct); break;
                default: break;
            }

            pthread_mutex_unlock(&g_sync_struct->m_mutex);
            g_sync_tracker->addRecord(cmd.m_src_thread_id,InterChiplet::dumpCmd(cmd),std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-service_start).count());
        }
    }
}

// =============================================================================
// parse_command for remote worker processes
// =============================================================================

static void parse_command_remote(char* __pipe_buf, DistProcessStruct* __proc_struct,
                                 int __stdin_fd, zmq::socket_t* zmq_dealer) {
    std::string line = std::string(__pipe_buf);
    std::vector<std::string> lines;

    int start_idx = 0;
    for (std::size_t i = 0; i < line.size(); i++) {
        if (line[i] == '\n') {
            lines.push_back(line.substr(start_idx, i + 1 - start_idx));
            start_idx = i + 1;
        }
    }
    if (start_idx < line.size()) {
        lines.push_back(line.substr(start_idx, line.size() - start_idx));
    }

    if (!__proc_struct->m_unfinished_line.empty()) {
        lines[0] = __proc_struct->m_unfinished_line + lines[0];
        __proc_struct->m_unfinished_line = "";
    }
    if (lines.back().find('\n') == std::string::npos) {
        __proc_struct->m_unfinished_line = lines.back();
        lines.pop_back();
    }

    for (const std::string& l : lines) {
        if (l.substr(0, 10) == "[INTERCMD]") {
            // InterChiplet::SyncCommand parsed_cmd = InterChiplet::parseCmd(l);

            auto t_start = std::chrono::steady_clock::now();
            std::string encoded = ZmqComm::encodeRequest(
                __proc_struct->m_machine_id, __proc_struct->m_thread, __proc_struct->m_clock_rate, l);

            // ======== 注入控制流物理延迟 ========
            int ctrl_delay_ms = g_dist_config->getDelayMs(g_machine_id, g_dist_config->m_coordinator_id);
            if (ctrl_delay_ms > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ctrl_delay_ms));
            }
            // ====================================

            zmq::message_t empty_msg;
            zmq::message_t req_msg(encoded.data(), encoded.size());
            zmq_dealer->send(empty_msg, ZMQ_SNDMORE);
            zmq_dealer->send(req_msg, 0);

            zmq::message_t resp_empty, resp_msg;
            zmq_dealer->recv(&resp_empty, 0);
            zmq_dealer->recv(&resp_msg, 0);

            std::string resp_str(static_cast<char*>(resp_msg.data()), resp_msg.size());
            std::string response_data, relay_action, pipe_name, remote_data_addr;
            bool is_normal_file = false;
            ZmqComm::decodeResponse(resp_str, response_data, relay_action, pipe_name, remote_data_addr, is_normal_file);

            auto t_end = std::chrono::steady_clock::now();
            double elapsed_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
            InterChiplet::SyncCommand parsed_cmd = InterChiplet::parseCmd(l);
            parsed_cmd.m_src_thread_id = __proc_struct->m_thread;
            std::string cmd_type_str = InterChiplet::dumpCmd(parsed_cmd);
            g_sync_tracker->addRecord(__proc_struct->m_thread, cmd_type_str, elapsed_ms);

            // if (response_data == "__CYCLE_ACK__") continue;

            if (relay_action=="send_relay" || relay_action=="create_file" || relay_action=="create_fifo") {
                { std::lock_guard<std::mutex> guard(g_worker_pipe_mutex);g_worker_pipes.insert(pipe_name); }
                if (relay_action=="create_file") {
                    int fd=open(pipe_name.c_str(),O_WRONLY|O_CREAT|O_CLOEXEC,0664);
                    if (fd<0) { perror("worker spool");std::_Exit(1); }close(fd);
                } else if (mkfifo(pipe_name.c_str(),0664)<0 && errno!=EEXIST) { perror("worker FIFO");std::_Exit(1); }
                if (relay_action=="send_relay") {
                    int dst=g_dist_config->getMachineForChiplet(DIM_X(parsed_cmd.m_dst),DIM_Y(parsed_cmd.m_dst));
                    g_data_relay->startSendRelay(pipe_name,pipe_name,remote_data_addr,g_dist_config->getDelayMs(g_machine_id,dst));
                }
            }

            if (!response_data.empty()) {
                if (write(__stdin_fd, response_data.c_str(), response_data.size()) < 0) {
                    perror("write to child stdin");
                }
            }
        }
    }
}

// =============================================================================
// Bridge thread
// =============================================================================

#define PIPE_BUF_SIZE 1024

static void* bridge_thread(void* __args_ptr) {
    DistProcessStruct* proc_struct = (DistProcessStruct*)__args_ptr;
    bool is_coordinator_local = (g_role == "coordinator" && proc_struct->m_machine_id == g_machine_id);

    zmq::socket_t* zmq_dealer = nullptr;
    if (!is_coordinator_local) {
        zmq_dealer = new zmq::socket_t(*g_worker_ctx, zmq::socket_type::dealer);
        std::string identity = std::to_string(g_machine_id) + "." + std::to_string(proc_struct->m_thread);
        zmq_dealer->setsockopt(ZMQ_IDENTITY, identity.data(), identity.size());
        
        int linger = 5000;
        zmq_dealer->setsockopt(ZMQ_LINGER, &linger, sizeof(linger));
        
        zmq_dealer->connect(g_coordinator_addr);
    }

    int pipe_stdin[2], pipe_stdout[2], pipe_stderr[2];
    if (pipe2(pipe_stdin, O_CLOEXEC) == -1 || pipe2(pipe_stdout, O_CLOEXEC) == -1 || pipe2(pipe_stderr, O_CLOEXEC) == -1) {
        perror("pipe"); exit(EXIT_FAILURE);
    }

    char sub_dir_path[128];
    sprintf(sub_dir_path, "./proc_p%d_t%d", proc_struct->m_phase, proc_struct->m_thread);
    if (access(sub_dir_path, F_OK) == -1) {
        mkdir(sub_dir_path, 0775);
    }

    pid_t pid = fork();
    if (pid == -1) { perror("fork"); exit(EXIT_FAILURE); }

    if (pid == 0) {
        close(pipe_stdin[1]); close(pipe_stdout[0]); close(pipe_stderr[0]);
        dup2(pipe_stdin[0], STDIN_FILENO); dup2(pipe_stdout[1], STDOUT_FILENO); dup2(pipe_stderr[1], STDERR_FILENO);

        if (chdir(sub_dir_path) < 0) perror("chdir");
        if (!proc_struct->m_pre_copy.empty()) {
            std::string cp_cmd = std::string("cp ") + proc_struct->m_pre_copy + " .";
            if (system(cp_cmd.c_str()) != 0) perror("system");
        }

        int argc = proc_struct->m_args.size();
        char** args_list = new char*[argc + 2];
        args_list[0] = new char[proc_struct->m_command.size() + 1];
        strcpy(args_list[0], proc_struct->m_command.c_str());
        for (int i = 0; i < argc; i++) {
            args_list[i + 1] = new char[proc_struct->m_args[i].size() + 1];
            strcpy(args_list[i + 1], proc_struct->m_args[i].c_str());
        }
        args_list[argc + 1] = NULL;

        execvp(args_list[0], args_list);
        perror("execvp"); exit(EXIT_FAILURE);
    } else {
        spdlog::info("Start simulation process {}. Command: {}", pid, proc_struct->m_command);
        proc_struct->m_pid2 = pid;

        close(pipe_stdin[0]); close(pipe_stdout[1]); close(pipe_stderr[1]);
        int stdin_fd = pipe_stdin[1], stdout_fd = pipe_stdout[0], stderr_fd = pipe_stderr[0];
        pollfd fd_list[2] = {{stdout_fd, POLLIN, 0}, {stderr_fd, POLLIN, 0}};

        std::ofstream log_file(std::string(sub_dir_path) + "/" + proc_struct->m_log_file);
        char* pipe_buf = new char[PIPE_BUF_SIZE + 1]; 
        bool to_stdout = proc_struct->m_to_stdout;

        while (true) {
            int res = poll(fd_list, 2, 1000);
            if (res == -1) { perror("poll"); break; }

            bool has_stdout = false;
            if (fd_list[0].revents & POLLIN) {
                has_stdout = true;
                int bytes = read(stdout_fd, pipe_buf, PIPE_BUF_SIZE);
                if (bytes <= 0) break;
                pipe_buf[bytes] = '\0';
                log_file.write(pipe_buf, bytes).flush();
                if (to_stdout) { std::cout.write(pipe_buf, bytes); std::cout.flush(); }
                
                if (is_coordinator_local) parse_command_local(pipe_buf, proc_struct, stdin_fd);
                else parse_command_remote(pipe_buf, proc_struct, stdin_fd, zmq_dealer);
            }
            if (fd_list[1].revents & POLLIN) {
                has_stdout = true;
                int bytes = read(stderr_fd, pipe_buf, PIPE_BUF_SIZE);
                if (bytes <= 0) break;
                pipe_buf[bytes] = '\0';
                log_file.write(pipe_buf, bytes).flush();
                if (to_stdout) { std::cerr.write(pipe_buf, bytes); std::cerr.flush(); }

                if (is_coordinator_local) parse_command_local(pipe_buf, proc_struct, stdin_fd);
                else parse_command_remote(pipe_buf, proc_struct, stdin_fd, zmq_dealer);
            }

            int status;
            if (!has_stdout && (waitpid(pid, &status, WNOHANG) > 0)) {
                if (!WIFEXITED(status) || WEXITSTATUS(status)) {
                    spdlog::error("Child thread {} failed: wait status {}",proc_struct->m_thread,status);
                    std::_Exit(1); // launcher terminates all remaining machines
                }
                spdlog::info("Child thread {} exited, wait status {}",proc_struct->m_thread,status);
                break;
            }
        }
        delete[] pipe_buf;
        close(stdin_fd);close(stdout_fd);close(stderr_fd); 
    }

    if (is_coordinator_local) {
        pthread_mutex_lock(&proc_struct->m_sync_struct->m_mutex);
        proc_struct->m_sync_struct->m_cycle_struct.exitThread(proc_struct->m_thread, proc_struct->m_sync_struct);
        pthread_mutex_unlock(&proc_struct->m_sync_struct->m_mutex);
    } else {
        std::string encoded = ZmqComm::encodeRequest(proc_struct->m_machine_id, proc_struct->m_thread, proc_struct->m_clock_rate, "[INTERCMD] EXIT");
        zmq::message_t empty_msg;
        zmq::message_t req_msg(encoded.data(), encoded.size());
        zmq_dealer->send(empty_msg, ZMQ_SNDMORE);
        zmq_dealer->send(req_msg, 0);

        zmq::message_t resp_empty, resp_msg;
        zmq_dealer->recv(&resp_empty, 0);
        zmq_dealer->recv(&resp_msg, 0);
        
        zmq_dealer->close();
        delete zmq_dealer;
    }

    return nullptr;
}

// =============================================================================
// Start barrier
// =============================================================================

static void start_barrier_coordinator(int num_workers) {
    if (num_workers <= 0) {
        g_all_started = true;
        return;
    }
    spdlog::info("Coordinator waiting for {} workers to connect...", num_workers);

    int ready_count = 0;
    std::vector<std::string> worker_identities;
    while (ready_count < num_workers) {
        zmq::message_t identity_msg, empty_msg, payload_msg;
        g_zmq_router->recv(&identity_msg, 0);
        g_zmq_router->recv(&empty_msg, 0);
        g_zmq_router->recv(&payload_msg, 0);

        std::string payload(static_cast<char*>(payload_msg.data()), payload_msg.size());
        if (payload == "__READY__") {
            worker_identities.push_back(std::string(static_cast<char*>(identity_msg.data()), identity_msg.size()));
            ready_count++;
        }
    }

    for (auto& identity : worker_identities) {
        zmq::message_t id_msg(identity.data(), identity.size());
        zmq::message_t empty, start_msg("__START__", 9);
        g_zmq_router->send(id_msg, ZMQ_SNDMORE);
        g_zmq_router->send(empty, ZMQ_SNDMORE);
        g_zmq_router->send(start_msg, 0);
    }
    g_all_started = true;
    spdlog::info("Coordinator: all workers ready, simulation starting.");
}

static void start_barrier_worker() {
    spdlog::info("Worker {}: sending READY to coordinator...", g_machine_id);
    zmq::socket_t dealer(*g_worker_ctx, zmq::socket_type::dealer);
    std::string identity = "barrier_" + std::to_string(g_machine_id);
    dealer.setsockopt(ZMQ_IDENTITY, identity.data(), identity.size());
    
    int linger = 5000;
    dealer.setsockopt(ZMQ_LINGER, &linger, sizeof(linger));
    
    dealer.connect(g_coordinator_addr);

    zmq::message_t empty, ready_msg("__READY__", 9);
    dealer.send(empty, ZMQ_SNDMORE);
    dealer.send(ready_msg, 0);

    zmq::message_t resp_empty, resp_msg;
    dealer.recv(&resp_empty, 0);
    dealer.recv(&resp_msg, 0);

    std::string resp(static_cast<char*>(resp_msg.data()), resp_msg.size());
    if (resp == "__START__") {
        g_all_started = true;
        spdlog::info("Worker {}: received START, simulation starting.", g_machine_id);
    }
    dealer.close();
}

// =============================================================================
// Simulation Execution (Single-Stage Launch)
// =============================================================================

static InterChiplet::InnerTimeType run_simulation(
    const std::vector<DistProcessConfig>& phase1_procs,
    const std::vector<DistProcessConfig>& phase2_procs) {
    
    auto local_phase1 = g_dist_config->getProcessesForMachine(phase1_procs, g_machine_id);
    auto local_phase2 = g_dist_config->getProcessesForMachine(phase2_procs, g_machine_id);

    spdlog::info("Machine {}: {} phase1 processes, {} phase2 processes", g_machine_id, local_phase1.size(), local_phase2.size());


    int thread_i = 0;
    std::vector<DistProcessStruct*> proc_struct_list;

    auto start_threads = [&](const std::vector<DistProcessConfig>& configs, int phase) {
        for (auto& proc_cfg : configs) {
            DistProcessStruct* proc_struct = new DistProcessStruct(proc_cfg);
            proc_struct->m_phase = phase;

            int global_idx = 0;
            const auto& all_procs = (phase == 1) ? phase1_procs : phase2_procs;
            for (size_t j = 0; j < all_procs.size(); j++) {
                if (all_procs[j].m_machine_id == proc_cfg.m_machine_id &&
                    all_procs[j].m_command == proc_cfg.m_command &&
                    all_procs[j].m_chiplet_x == proc_cfg.m_chiplet_x &&
                    all_procs[j].m_chiplet_y == proc_cfg.m_chiplet_y) {
                    global_idx = j;
                    break;
                }
            }
            proc_struct->m_thread = phase == 1 ? global_idx : global_idx + phase1_procs.size();
            proc_struct->m_sync_struct = g_sync_struct;

            int res = pthread_create(&proc_struct->m_thread_id, NULL, bridge_thread, (void*)proc_struct);
            if (res < 0) { perror("pthread_create"); exit(EXIT_FAILURE); }

            if (g_role == "coordinator" && phase == 2) {
                if (proc_struct->m_is_noi) {
                    g_sync_struct->m_noi_thread_i = proc_struct->m_thread;
                    g_sync_struct->m_noi_trace_file_name = "noi_trace.txt";
                    g_sync_struct->m_noi_bench_file_name = "noi_bench.txt";
                }
                if (proc_struct->m_is_shared_mem) {
                    g_sync_struct->m_shared_mem_thread_i = proc_struct->m_thread;
                }
            }

            proc_struct_list.push_back(proc_struct);
            thread_i++;
        }
    };

    start_threads(local_phase1, 1);
    start_threads(local_phase2, 2);

    for (auto& proc_struct : proc_struct_list) {
        pthread_join(proc_struct->m_thread_id, NULL);
        delete proc_struct;
    }
    spdlog::info("All local processes on machine {} have exited.", g_machine_id);

    InterChiplet::InnerTimeType res_cycle = 0;
    if (g_role == "coordinator") {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        for (auto& pipe_name : g_sync_struct->m_pipe_struct.pipeSet()) {
            remove(pipe_name.c_str());
        }
        cleanup_buffer_text_files();

        // double phase2_clock = phase2_procs.size() > 0 ? phase2_procs[0].m_clock_rate : 1.0;
        // g_sync_struct->m_bench_list.dumpBench("bench.txt", phase2_clock);
        
        res_cycle = g_sync_struct->m_cycle_struct.getMaxCycle();
        // Keep synchronization state alive until the remote event loop stops.
    } else {
        for (const auto& pipe_name : g_worker_pipes) {
            remove(pipe_name.c_str());
        }
        g_worker_pipes.clear();
        cleanup_buffer_text_files();
    }

    return res_cycle;
}

// =============================================================================
// Main
// =============================================================================

int main(int argc, const char* argv[]) {
    CLI::App app{"Distributed Single-Stage LegoSim Chiplet Simulator"};

    std::string bench_file;
    std::string cwd;
    std::string role = "coordinator";
    int machine_id = 0;
    bool debug = false;

    app.add_option("bench", bench_file, "Benchmark configuration file (.yml)")->required()->check(CLI::ExistingFile);
    app.add_option("--role", role, "Role: 'coordinator' or 'worker'")->default_val("coordinator");
    app.add_option("--machine-id", machine_id, "Machine ID")->default_val(0);
    app.add_option("--cwd", cwd, "Working directory")->check(CLI::ExistingPath);
    app.add_flag("--debug", debug, "Print debug information");

    try { app.parse(argc, argv); } catch (const CLI::ParseError& e) { return app.exit(e); }

    g_role = role; g_machine_id = machine_id;

    if (debug) spdlog::set_level(spdlog::level::debug);
    
    spdlog::info("==== LegoSim Distributed Single-Stage Chiplet Simulator ====");
    spdlog::info("Role: {}  Machine ID: {}", g_role, g_machine_id);

    if (!cwd.empty() && access(cwd.c_str(), F_OK) == 0) {
        if (chdir(cwd.c_str()) < 0) perror("chdir");
        spdlog::info("Working directory: {}", get_current_dir_name());
    }

    g_dist_config = new DistBenchmarkConfig(bench_file);
    g_coordinator_addr = g_dist_config->getCoordinator().cmdAddr();

    if (g_role != "coordinator" && g_role != "worker") { spdlog::error("Invalid role"); return 2; }
    if ((g_role == "coordinator") != (g_machine_id == g_dist_config->m_coordinator_id)) {
        spdlog::error("Role and coordinator machine ID disagree"); return 2;
    }
    if (g_role == "coordinator") {
        g_sync_struct = new SyncStruct(g_dist_config->m_phase1_proc_cfg_list.size());
        for (size_t i=0; i<g_dist_config->m_phase2_proc_cfg_list.size(); ++i) {
            const auto &p=g_dist_config->m_phase2_proc_cfg_list[i];
            if (p.m_machine_id != g_machine_id) { spdlog::error("Phase2 must be on coordinator"); return 2; }
            if (p.is_noi) {
                g_sync_struct->m_noi_thread_i=g_dist_config->m_phase1_proc_cfg_list.size()+i;
                g_sync_struct->m_noi_trace_file_name="noi_trace.txt";
                g_sync_struct->m_noi_bench_file_name="noi_bench.txt";
            }
        }
        std::ofstream("noi_bench.txt",std::ios::trunc);std::ofstream("noi_trace.txt",std::ios::trunc);
    }
    g_data_relay = new ZmqComm::DataRelayManager();
    g_data_relay->startInbox(g_dist_config->getMachine(g_machine_id).dataBindAddr());
    g_sync_tracker = new ZmqComm::SyncTimeTracker();

    std::set<int> worker_machine_ids;
    for (auto& proc : g_dist_config->m_phase1_proc_cfg_list) worker_machine_ids.insert(proc.m_machine_id);
    for (auto& proc : g_dist_config->m_phase2_proc_cfg_list) worker_machine_ids.insert(proc.m_machine_id);
    int num_workers = worker_machine_ids.size() - 1;

    pthread_t coordinator_thread_id;
    if (g_role == "coordinator") {
        g_zmq_ctx = new zmq::context_t(2);
        g_zmq_router = new zmq::socket_t(*g_zmq_ctx, zmq::socket_type::router);
        
        int linger = 5000;
        g_zmq_router->setsockopt(ZMQ_LINGER, &linger, sizeof(linger));
        int rcvhwm = 0;
        g_zmq_router->setsockopt(ZMQ_RCVHWM, &rcvhwm, sizeof(rcvhwm));
        
        g_zmq_router->bind(g_dist_config->getCoordinator().cmdBindAddr());

        g_vfd_mgr = new ZmqComm::VirtualFdManager();
        start_barrier_coordinator(num_workers);

        g_coordinator_running = true;
        pthread_create(&coordinator_thread_id, NULL, coordinator_event_loop, NULL);
    } else {
        g_worker_ctx = new zmq::context_t(2);
        start_barrier_worker();
    }

    struct timeval simstart, simend;
    gettimeofday(&simstart, 0);

    spdlog::info("**** Start Distributed Single-Stage Simulation ****");
    InterChiplet::InnerTimeType sim_cycle = run_simulation(g_dist_config->m_phase1_proc_cfg_list, g_dist_config->m_phase2_proc_cfg_list);

    gettimeofday(&simend, 0);
    unsigned long elapsed_sec = simend.tv_sec - simstart.tv_sec;
    spdlog::info("**** End of Simulation ****");
    
    if (g_role == "coordinator") {
        spdlog::info("Benchmark elapses {} cycle.", static_cast<InterChiplet::TimeType>(sim_cycle));
    }
    spdlog::info("Simulation elapsed {}d {}h {}m {}s.", elapsed_sec / 3600 / 24, (elapsed_sec / 3600) % 24, (elapsed_sec / 60) % 60, elapsed_sec % 60);

    g_sync_tracker->dump("sync_time_machine_" + std::to_string(g_machine_id) + ".csv");

    if (g_role == "coordinator") {
        g_coordinator_running = false;
        pthread_join(coordinator_thread_id, NULL);
        g_zmq_router->close(); delete g_zmq_router;
        delete g_zmq_ctx; delete g_vfd_mgr;
        delete g_sync_struct;g_sync_struct=nullptr;
    } else {
        delete g_worker_ctx;
    }
    delete g_data_relay; delete g_sync_tracker; delete g_dist_config;
    // std::cout << "exited main" << std::endl;

    return g_child_failures.load() ? 1 : 0;
}
