#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <cstdlib>
#include <ctime>
#include <cstring>
#include <vector>
#include <string>

#include "benchmark_yaml.h"
#include "cmd_handler.h"
#include "cmdline_options.h"
#include "spdlog/spdlog.h"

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

/**
 * @brief Data structure of process configuration.
 * * 用于保存从配置中解析出的单个进程上下文信息，并在多线程桥接中传递。
 */
class ProcessStruct {
public:
    ProcessStruct(const ProcessConfig &__config)
        : m_command(__config.m_command), m_args(__config.m_args),
          m_log_file(__config.m_log_file), m_to_stdout(__config.m_to_stdout),
          m_clock_rate(__config.m_clock_rate), m_pre_copy(__config.m_pre_copy),
          m_unfinished_line(), m_thread_id(), m_pid(-1), m_pid2(-1), m_exit_status(0),
          m_sync_struct(NULL), m_is_noi(__config.is_noi),
          m_is_shared_mem(__config.is_shared_mem) {}

public:
    // Configuration.
    std::string m_command;                  ///< 进程启动命令
    std::vector<std::string> m_args;        ///< 进程参数列表
    std::string m_log_file;                 ///< 日志文件路径
    bool m_to_stdout;                       ///< 是否输出到标准输出
    double m_clock_rate;                    ///< 时钟频率倍率
    std::string m_pre_copy;                 ///< 预拷贝的文件路径

    std::string m_unfinished_line;          ///< 管道读取时未结束的半截命令行缓存

    // Indentify
    int m_phase;                            ///< 所属执行阶段
    int m_thread;                           ///< 线程 ID (内部索引)
    bool m_is_noi;                          ///< 是否为 NoI (Network-on-Interposer) 模拟器
    bool m_is_shared_mem;                   ///< 是否为共享内存模拟器

    pthread_t m_thread_id;                  ///< 绑定的 pthread 句柄
    int m_pid;                              ///< 预留 PID 字段
    int m_pid2;                             ///< 实际的子进程 PID
    int m_exit_status;                      ///< Child wait status, checked after join

    /**
     * @brief Pointer to synchronize structure.
     * 指向全局同步结构体的指针，用于跨线程同步。
     */
    SyncStruct *m_sync_struct;
};

/**
 * @brief 解析来自管道的命令输出
 * @param __pipe_buf 管道读取到的字符缓冲区
 * @param __proc_struct 对应的进程数据结构
 * @param __stdin_fd 目标进程的标准输入文件描述符
 */
void parse_command(char *__pipe_buf, ProcessStruct *__proc_struct, int __stdin_fd) {
    std::string line = std::string(__pipe_buf);
    std::vector<std::string> lines;

    // 1. 根据换行符拆分数据流为单行命令
    int start_idx = 0;
    for (std::size_t i = 0; i < line.size(); i++) {
        if (line[i] == '\n') {
            lines.push_back(line.substr(start_idx, i + 1 - start_idx));
            start_idx = i + 1;
        }
    }
    // 处理最后一行可能没有换行符的情况
    if (start_idx < line.size()) {
        lines.push_back(line.substr(start_idx, line.size() - start_idx));
    }

    // 2. 拼接上次未读完的半行数据
    if (!__proc_struct->m_unfinished_line.empty()) {
        lines[0] = __proc_struct->m_unfinished_line + lines[0];
        __proc_struct->m_unfinished_line = "";
    }
    // 检查最后一行是否完整，不完整则缓存
    if (lines.back().find('\n') == std::string::npos) {
        __proc_struct->m_unfinished_line = lines.back();
        lines.pop_back();
    }

    // 3. 遍历并解析所有带有 [INTERCMD] 前缀的内部指令
    for (const std::string& l : lines) {
        if (l.substr(0, 10) == "[INTERCMD]") {
            InterChiplet::SyncCommand cmd = InterChiplet::parseCmd(l);
            cmd.m_stdin_fd = __stdin_fd;
            cmd.m_clock_rate = __proc_struct->m_clock_rate;
            cmd.m_cycle1 = cmd.m_cycle1 / __proc_struct->m_clock_rate; // 频率归一化

            // 【加锁】保护全局同步结构体的并发修改
            pthread_mutex_lock(&__proc_struct->m_sync_struct->m_mutex);

            // 如果是特殊同步或通信命令，为描述符打上对应的 Flag 标记
            if (cmd.m_type == InterChiplet::SC_BARRIER ||
                cmd.m_type == InterChiplet::SC_SEND ||
                cmd.m_type == InterChiplet::SC_LOCK ||
                cmd.m_type == InterChiplet::SC_UNLOCK ||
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

            __proc_struct->m_sync_struct->m_hier_sync_tree.validateStaticCommand(cmd);
            // 根据指令类型分发给具体的 Handler 逻辑处理
            switch (cmd.m_type) {
                case InterChiplet::SC_READ_BATCH:
                case InterChiplet::SC_WRITE_BATCH:
                    handle_batch_cmd(cmd,__proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_CYCLE:
                    handle_cycle_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_BARRIER:
                    handle_barrier_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_SEND:
                case InterChiplet::SC_RECEIVE:
                    handle_pipe_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_LOCK:
                    handle_lock_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_UNLOCK:
                    handle_unlock_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_LAUNCH:
                    handle_launch_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_WAITLAUNCH:
                    handle_waitlaunch_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_READ:
                    handle_read_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                case InterChiplet::SC_WRITE:
                    handle_write_cmd(cmd, __proc_struct->m_sync_struct);
                    break;
                default:
                    break;
            }

            // 解锁
            pthread_mutex_unlock(&__proc_struct->m_sync_struct->m_mutex);

            // 在全局锁之外把 GM 消息投递到各 GM 线程的管道。不同域的事件
            // 由不同的叶子 GM 线程并发处理，互相之间没有共享锁。
            gm_outbox_flush(__proc_struct->m_sync_struct);
        }
    }
}

#define PIPE_BUF_SIZE 1024

/**
 * @brief 桥接线程主函数，负责启动子进程并通过管道进行通信
 * @param __args_ptr 传入的 ProcessStruct 结构体指针
 */
void *bridge_thread(void *__args_ptr) {
    ProcessStruct *proc_struct = static_cast<ProcessStruct*>(__args_ptr);

    int pipe_stdin[2];  // 传给子进程的 stdin
    int pipe_stdout[2]; // 读取子进程的 stdout
    int pipe_stderr[2]; // 读取子进程的 stderr

    // Optional close-on-exec prevents unrelated concurrently forked backends
    // from retaining a writer and delaying EOF until the bridge poll timeout.
    const char *cloexec = std::getenv("LEGOSIM_V2_BRIDGE_CLOEXEC");
    const int pipe_flags = cloexec && std::atoi(cloexec) ? O_CLOEXEC : 0;
    if (pipe2(pipe_stdin, pipe_flags) == -1 || pipe2(pipe_stdout, pipe_flags) == -1 || pipe2(pipe_stderr, pipe_flags) == -1) {
        perror("pipe");
        exit(EXIT_FAILURE);
    }

    // 创建子进程专属的运行目录
    std::string sub_dir_path = "./proc_p" + std::to_string(proc_struct->m_phase) + "_t" + std::to_string(proc_struct->m_thread);
    if (access(sub_dir_path.c_str(), F_OK) == -1) {
        mkdir(sub_dir_path.c_str(), 0775);
    }

    pid_t pid = fork();
    if (pid == -1) {
        perror("fork");
        exit(EXIT_FAILURE);
    }

    if (pid == 0) { 
        // ================= 子进程逻辑 =================
        close(pipe_stdin[1]);
        close(pipe_stdout[0]);
        close(pipe_stderr[0]);

        // 重定向标准流到管道
        dup2(pipe_stdin[0], STDIN_FILENO);
        dup2(pipe_stdout[1], STDOUT_FILENO);
        dup2(pipe_stderr[1], STDERR_FILENO);

        // 切换到工作目录
        if (chdir(sub_dir_path.c_str()) < 0) perror("chdir");
        
        // 拷贝预制依赖文件
        if (!proc_struct->m_pre_copy.empty()) {
            std::string cp_cmd = "cp " + proc_struct->m_pre_copy + " .";
            if (system(cp_cmd.c_str()) != 0) perror("system");
        }

        // 构建启动参数
        std::vector<char*> args_list;
        args_list.push_back(const_cast<char*>(proc_struct->m_command.c_str()));
        for (const auto& arg : proc_struct->m_args) {
            args_list.push_back(const_cast<char*>(arg.c_str()));
        }
        args_list.push_back(nullptr);

        // 执行模拟器进程
        execvp(args_list[0], args_list.data());
        perror("execvp"); // 若执行失败才会走到这里
        exit(EXIT_FAILURE);
        
    } else { 
        // ================= 父进程(桥接)逻辑 =================
        spdlog::info("Start simulation process {}. thread id {}. Command: {}", pid, proc_struct->m_thread, proc_struct->m_command);
        proc_struct->m_pid2 = pid;

        close(pipe_stdin[0]);
        close(pipe_stdout[1]);
        close(pipe_stderr[1]);
        
        int stdin_fd = pipe_stdin[1];
        int stdout_fd = pipe_stdout[0];
        int stderr_fd = pipe_stderr[0];

        // 监听 stdout 和 stderr 的读事件
        pollfd fd_list[2] = {{stdout_fd, POLL_IN, 0}, {stderr_fd, POLL_IN, 0}};

        std::ofstream log_file(sub_dir_path + "/" + proc_struct->m_log_file);
        std::time_t t = std::time(nullptr);
        std::tm *now = std::localtime(&t);
        log_file << "Execution starts at " << (now->tm_year + 1900) << "-"
                 << (now->tm_mon + 1) << "-" << now->tm_mday << "  "
                 << now->tm_hour << ":" << now->tm_min << ":" << now->tm_sec << std::endl;

        // 使用 new char[] 分配内存
        char *pipe_buf = new char[PIPE_BUF_SIZE + 1];
        bool to_stdout = proc_struct->m_to_stdout;
        bool reaped = false;
        
        // 持续轮询直至子进程结束
        while (true) {
            int res = poll(fd_list, 2, 1000);
            if (res == -1) {
                perror("poll");
                break;
            }

            bool has_stdout = false;
            // 检查 stdout
            if (fd_list[0].revents & POLL_IN) {
                has_stdout = true;
                int read_bytes = read(stdout_fd, pipe_buf, PIPE_BUF_SIZE);
                if (read_bytes <= 0) break;
                
                pipe_buf[read_bytes] = '\0';
                log_file.write(pipe_buf, read_bytes).flush(); // 记录日志
                
                if (to_stdout) {
                    std::cout.write(pipe_buf, read_bytes);
                    std::cout.flush();
                }
                // 解析命令
                parse_command(pipe_buf, proc_struct, stdin_fd);
            }
            
            // 检查 stderr
            if (fd_list[1].revents & POLL_IN) {
                has_stdout = true;
                int read_bytes = read(stderr_fd, pipe_buf, PIPE_BUF_SIZE);
                if (read_bytes <= 0) break;
                
                pipe_buf[read_bytes] = '\0';
                log_file.write(pipe_buf, read_bytes).flush();
                
                if (to_stdout) {
                    std::cerr.write(pipe_buf, read_bytes);
                    std::cerr.flush();
                }
                parse_command(pipe_buf, proc_struct, stdin_fd);
            }

            // 若无新输出，检查子进程是否已结束
            int status;
            if (!has_stdout && (waitpid(pid, &status, WNOHANG) > 0)) {
                proc_struct->m_exit_status = status;
                reaped = true;
                if (status == 0) {
                    spdlog::info("Simulation process {} terminate with status = {}.", proc_struct->m_pid2, status);
                } else {
                    spdlog::error("Simulation process {} terminate with status = {}.", proc_struct->m_pid2, status);
                }
                break;
            }
        }
        
        if (!reaped) {
            while (waitpid(pid, &proc_struct->m_exit_status, 0) < 0 && errno == EINTR) {}
        }

        // BUG FIX: 修复内存泄漏，数组必须用 delete[]
        delete[] pipe_buf;
    }
    
    // BUG FIX: 退出线程时对计数器和标志位做修改，需要加锁保护防止 Race Condition
    pthread_mutex_lock(&proc_struct->m_sync_struct->m_mutex);
    if (proc_struct->m_phase == 1)
        proc_struct->m_sync_struct->m_cycle_struct.exitThread(proc_struct->m_thread, proc_struct->m_sync_struct);
    pthread_mutex_unlock(&proc_struct->m_sync_struct->m_mutex);
    gm_outbox_flush(proc_struct->m_sync_struct);

    return nullptr;
}

/**
 * @brief 执行 Phase 1 与 Phase 2 模拟的主控循环
 */
InterChiplet::InnerTimeType __loop_phase_one(const std::vector<ProcessConfig> &__proc_phase1_cfg_list,
                                             const std::vector<ProcessConfig> &__proc_phase2_cfg_list,
                                             const CmdLineOptions &__options, bool &failed) {
    SyncStruct *g_sync_structure = new SyncStruct(__proc_phase1_cfg_list.size());
    g_sync_structure->m_progress_period = __options.m_progress_period;
    for (size_t i=0;i<__proc_phase1_cfg_list.size();++i)
        g_sync_structure->m_progress_periods[i]=__proc_phase1_cfg_list[i].m_progress_period
            ? __proc_phase1_cfg_list[i].m_progress_period : __options.m_progress_period;
    g_sync_structure->m_hier_sync_tree.configure(
        __options.m_sync_tree, __options.m_sync_tree_profile_window,
        __options.m_sync_tree_phase_cycles, __options.m_sync_tree_fanout,
        __options.m_sync_tree_base_overhead,
        __options.m_sync_tree_cross_overhead,
        __options.m_sync_tree_output,
        __options.m_sync_tree_locality_threshold);
    // Configure before starting bridge threads; all NoI state remains in one process.
    const std::string partition_path = __options.m_noi_partition_file[0] == '/'
        ? __options.m_noi_partition_file
        : std::string(get_current_dir_name()) + "/" + __options.m_noi_partition_file;
    setenv("LEGOSIM_V2_NOI_WORKERS", std::to_string(__options.m_noi_workers).c_str(), 1);
    setenv("LEGOSIM_V2_NOI_PARTITION_FILE", partition_path.c_str(), 1);
    setenv("LEGOSIM_V2_NOI_STATS", "../noi_parallel_stats.txt", 1);
    // Never consume a partition left over from a previous run.
    std::ofstream initial_partition(partition_path.c_str(), std::ios::trunc);
    initial_partition << "version 0\n";
    initial_partition.close();
    if (__options.m_sync_tree)
        g_sync_structure->m_hier_sync_tree.setPartitionOutput(partition_path);
    int thread_i = 0;
    std::vector<ProcessStruct *> proc_struct_list;

    if (__options.m_sync_tree) {
        SyncStruct *sync_ptr = g_sync_structure;
        // GM 线程提交事件的汇聚点（sink 线程调用）：短暂持有全局锁，把
        // 所有 GM 已提交记录统一交给全局 NoI/popnet 提交路径，并触发一次
        // 步进检查。GM 仍可并行做同步判定，但网络仿真只有一个 popnet，
        // 因此同一全局网络中的链路/队列竞争不会被拆成多个独立网络。
        g_sync_structure->m_hier_sync_tree.setCommitSink(
            [sync_ptr](std::vector<GmCommittedEvent> &events) {
                pthread_mutex_lock(&sync_ptr->m_mutex);
                for (std::size_t i = 0; i < events.size(); ++i) {
                    sync_ptr->m_hier_sync_tree.noteCommitAtLevel(
                        events[i].level, events[i].leaf,
                        events[i].item.m_src_cycle);
                    sync_ptr->m_bench_list.insert(events[i].item);
                }
                sync_ptr->m_hier_sync_tree.runtime().acknowledgeDelivered(events);
                sync_ptr->m_cycle_struct.update(-1, -1.0, sync_ptr);
                pthread_mutex_unlock(&sync_ptr->m_mutex);
            });
    }

    if (!__options.m_static_leaf_file.empty())
        g_sync_structure->m_hier_sync_tree.installStaticLeaf(__options.m_static_leaf_file);

    // 辅助 Lambda 表达式：用于批量启动配置内的进程
    auto start_threads = [&](const std::vector<ProcessConfig>& configs, int phase) {
        for (const auto &proc_cfg : configs) {
            ProcessStruct *proc_struct = new ProcessStruct(proc_cfg);
            proc_struct->m_phase = phase;
            proc_struct->m_thread = thread_i;
            proc_struct->m_sync_struct = g_sync_structure;
            
            // 特殊标识与文件指派 (NoI 与共享内存)
            if (phase == 2) {
                if (proc_struct->m_is_noi) {
                    g_sync_structure->m_noi_thread_i = thread_i;
                    g_sync_structure->m_noi_trace_file_name = "noi_trace.txt";
                    g_sync_structure->m_noi_bench_file_name = "noi_bench.txt";
                }
                if (proc_struct->m_is_shared_mem) {
                    g_sync_structure->m_shared_mem_thread_i = thread_i;
                }
            }
            if (pthread_create(&(proc_struct->m_thread_id), nullptr, bridge_thread, proc_struct) < 0) {
                perror("pthread_create");
                exit(EXIT_FAILURE);
            }

            proc_struct_list.push_back(proc_struct);
            ++thread_i;
        }
    };

    // 启动两个 Phase 的所有线程
    start_threads(__proc_phase1_cfg_list, 1);
    start_threads(__proc_phase2_cfg_list, 2);

    // 等待所有线程执行完毕
    for (auto &proc_struct : proc_struct_list) {
        pthread_join(proc_struct->m_thread_id, nullptr);
        failed = failed || proc_struct->m_exit_status != 0;
        delete proc_struct;
    }
    spdlog::info("All process has exit.");

    // 清理创建的管道文件
    for (const auto &pipe_name : g_sync_structure->m_pipe_struct.pipeSet()) {
        remove(pipe_name.c_str());
    }
    cleanup_buffer_text_files();

    InterChiplet::InnerTimeType res_cycle = g_sync_structure->m_cycle_struct.getMaxCycle();
    g_sync_structure->m_hier_sync_tree.finish();
    delete g_sync_structure;
    return res_cycle;
}

int main(int argc, const char *argv[]) {
    // 命令行解析
    CmdLineOptions options;
    if (options.parse(argc, argv) != 0) return 0;

    // 日志级别初始化
    if (options.m_debug) {
        spdlog::set_level(spdlog::level::debug);
    }
    spdlog::info("==== Single-Stage Chiplet Simulator ====");

    // 处理工作目录指定
    if (!options.m_cwd.empty() && access(options.m_cwd.c_str(), F_OK) == 0) {
        if (chdir(options.m_cwd.c_str()) < 0) perror("chdir");
        spdlog::info("Change working directory {}.", get_current_dir_name());
    }

    // 检查并加载 Benchmark 配置文件
    if (access(options.m_bench.c_str(), F_OK) < 0) {
        spdlog::error("Cannot find benchmark {}.", options.m_bench);
        exit(EXIT_FAILURE);
    }

    BenchmarkConfig configs(options.m_bench);
    spdlog::info("Load benchmark configuration from {}.", options.m_bench);

    struct timeval simstart, simend;
    gettimeofday(&simstart, nullptr);

    // 启动全局模拟循环
    bool failed = false;
    InterChiplet::InnerTimeType sim_cycle = __loop_phase_one(configs.m_phase1_proc_cfg_list, configs.m_phase2_proc_cfg_list, options, failed);

    if (failed) spdlog::error("Simulation failed: at least one backend exited unsuccessfully.");
    else spdlog::info("**** End of Simulation ****");
    gettimeofday(&simend, nullptr);
    unsigned long elaped_sec = simend.tv_sec - simstart.tv_sec;
    spdlog::info("Benchmark elapses {} cycle.", static_cast<InterChiplet::TimeType>(sim_cycle));
    spdlog::info("Simulation elapsed {}d {}h {}m {}s.", elaped_sec / 86400, (elaped_sec / 3600) % 24, (elaped_sec / 60) % 60, elaped_sec % 60);
    
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
