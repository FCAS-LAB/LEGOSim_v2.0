#pragma once

#include <boost/filesystem.hpp>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "yaml-cpp/yaml.h"
namespace fs = boost::filesystem;

/**
 * @defgroup distributed_config
 * @brief Distributed YAML configuration file interface.
 * @{
 */

class MachineConfig {
   public:
    int m_id;
    std::string m_host;
    int m_cmd_port;
    int m_data_port;

    MachineConfig() : m_id(-1), m_host("127.0.0.1"), m_cmd_port(15000), m_data_port(16000) {}
    MachineConfig(int id, const std::string& host, int cmd_port, int data_port)
        : m_id(id), m_host(host), m_cmd_port(cmd_port), m_data_port(data_port) {}

    std::string cmdAddr() const { return "tcp://" + m_host + ":" + std::to_string(m_cmd_port); }
    std::string dataAddr() const { return "tcp://" + m_host + ":" + std::to_string(m_data_port); }
    std::string dataBindAddr() const { return "tcp://*:" + std::to_string(m_data_port); }
    std::string cmdBindAddr() const { return "tcp://*:" + std::to_string(m_cmd_port); }
};

class DistProcessConfig {
   public:
    DistProcessConfig(const std::string& __cmd, const std::vector<std::string>& __args,
                      const std::string& __log, bool __to_stdout, double __clock_rate,
                      const std::string& __pre_copy, int __machine_id, int __chiplet_x,
                      int __chiplet_y, bool __is_noi = false, bool __is_shared_mem = false)
        : m_command(__cmd),
          m_args(__args),
          m_log_file(__log),
          m_to_stdout(__to_stdout),
          m_clock_rate(__clock_rate),
          m_pre_copy(__pre_copy),
          m_machine_id(__machine_id),
          m_chiplet_x(__chiplet_x),
          m_chiplet_y(__chiplet_y),
          is_noi(__is_noi),
          is_shared_mem(__is_shared_mem) {}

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
    // 新增：适配单轮架构的特殊模拟器标识
    bool is_noi;
    bool is_shared_mem;
};

class DistBenchmarkConfig {
   public:
    DistBenchmarkConfig(const std::string& file_name) {
        m_benchmark_root = fs::canonical(fs::path(file_name)).parent_path().string();
        if (getenv("SIMULATOR_ROOT") == NULL) {
            std::cerr << "The environment variable SIMULATOR_ROOT is not defined.\n";
            exit(EXIT_FAILURE);
        } else {
            m_simulator_root = getenv("SIMULATOR_ROOT");
        }

        YAML::Node config;
        try {
            config = YAML::LoadFile(file_name);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit(EXIT_FAILURE);
        }

        yaml_parse(config);
        extend_env_var();
        build_chiplet_map();
    }

    void yaml_parse(const YAML::Node& config) {
        if (config["machines"]) {
            for (auto it = config["machines"].begin(); it != config["machines"].end(); ++it) {
                MachineConfig mc;
                mc.m_id = (*it)["id"].as<int>();
                mc.m_host = (*it)["host"].as<std::string>();
                mc.m_cmd_port = (*it)["cmd_port"].as<int>();
                mc.m_data_port = (*it)["data_port"].as<int>();
                m_machines[mc.m_id] = mc;
            }
        }
        m_coordinator_id = config["coordinator"].as<int>(0);

        if (config["latency_matrix"]) {
            for (auto it = config["latency_matrix"].begin(); it != config["latency_matrix"].end(); ++it) {
                int src = it->first.as<int>();
                for (auto dst_it = it->second.begin(); dst_it != it->second.end(); ++dst_it) {
                    int dst = dst_it->first.as<int>();
                    int delay = dst_it->second.as<int>();
                    m_latency_matrix[src][dst] = delay;
                }
            }
        }

        m_phase1_proc_cfg_list = yaml_parse_phase(config["phase1"]);
        m_phase2_proc_cfg_list = yaml_parse_phase(config["phase2"]);
    }

    int getDelayMs(int src_machine, int dst_machine) const {
        auto src_it = m_latency_matrix.find(src_machine);
        if (src_it != m_latency_matrix.end()) {
            auto dst_it = src_it->second.find(dst_machine);
            if (dst_it != src_it->second.end()) {
                return dst_it->second;
            }
        }
        return 0; // 若未配置，默认延迟为 0ms
    }

   private:
    std::vector<DistProcessConfig> yaml_parse_phase(const YAML::Node& config) {
        std::vector<DistProcessConfig> proc_list;
        for (auto it = config.begin(); it != config.end(); ++it) {
            proc_list.push_back(yaml_parse_process(*it));
        }
        return proc_list;
    }

    DistProcessConfig yaml_parse_process(const YAML::Node& config) {
        std::string pre_copy;
        if (config["pre_copy"]) pre_copy = config["pre_copy"].as<std::string>();
        
        int machine_id = config["machine_id"] ? config["machine_id"].as<int>() : 0;
        int chiplet_x = config["chiplet_x"] ? config["chiplet_x"].as<int>() : -1;
        int chiplet_y = config["chiplet_y"] ? config["chiplet_y"].as<int>() : -1;
        bool is_noi = config["is_noi"] ? config["is_noi"].as<bool>() : false;
        bool is_shared_mem = config["is_shared_mem"] ? config["is_shared_mem"].as<bool>() : false;

        return DistProcessConfig(config["cmd"].as<std::string>(),
                                 config["args"].as<std::vector<std::string>>(),
                                 config["log"].as<std::string>(),
                                 config["is_to_stdout"].as<bool>(),
                                 config["clock_rate"].as<double>(), pre_copy, machine_id, chiplet_x,
                                 chiplet_y, is_noi, is_shared_mem);
    }

    void extend_env_var() {
        for (auto& config : m_phase1_proc_cfg_list) extend_env_var_proc(config);
        for (auto& config : m_phase2_proc_cfg_list) extend_env_var_proc(config);
    }

    void extend_env_var_proc(DistProcessConfig& proc_config) {
        extend_env_var_string(proc_config.m_command);
        extend_env_var_string(proc_config.m_log_file);
        extend_env_var_string(proc_config.m_pre_copy);
        for (std::string& arg : proc_config.m_args) extend_env_var_string(arg);
    }

    void extend_env_var_string(std::string& __str) {
        std::size_t find_pos;
        while ((find_pos = __str.find("$SIMULATOR_ROOT")) != std::string::npos) {
            __str = __str.replace(find_pos, 15, m_simulator_root);
        }
        while ((find_pos = __str.find("$BENCHMARK_ROOT")) != std::string::npos) {
            __str = __str.replace(find_pos, 15, m_benchmark_root);
        }
    }

    void build_chiplet_map() {
        for (auto& proc : m_phase1_proc_cfg_list) {
            if (proc.m_chiplet_x >= 0 && proc.m_chiplet_y >= 0) {
                auto key = std::make_pair(proc.m_chiplet_x, proc.m_chiplet_y);
                m_chiplet_to_machine[key] = proc.m_machine_id;
            }
        }
    }

   public:
    int getMachineForChiplet(int chiplet_x, int chiplet_y) const {
        auto key = std::make_pair(chiplet_x, chiplet_y);
        auto it = m_chiplet_to_machine.find(key);
        if (it != m_chiplet_to_machine.end()) return it->second;
        return -1;
    }

    bool isCrossMachine(int src_x, int src_y, int dst_x, int dst_y) const {
        int src_machine = getMachineForChiplet(src_x, src_y);
        int dst_machine = getMachineForChiplet(dst_x, dst_y);
        if (src_machine < 0 || dst_machine < 0) return false;
        return src_machine != dst_machine;
    }

    const MachineConfig& getMachine(int id) const { return m_machines.at(id); }
    const MachineConfig& getCoordinator() const { return m_machines.at(m_coordinator_id); }

    std::vector<DistProcessConfig> getProcessesForMachine(
        const std::vector<DistProcessConfig>& all_procs, int machine_id) const {
        std::vector<DistProcessConfig> result;
        for (auto& proc : all_procs) {
            if (proc.m_machine_id == machine_id) result.push_back(proc);
        }
        return result;
    }

   public:
    std::string m_benchmark_root;
    std::string m_simulator_root;
    std::map<int, MachineConfig> m_machines;

    std::map<int, std::map<int, int>> m_latency_matrix;

    int m_coordinator_id;
    std::vector<DistProcessConfig> m_phase1_proc_cfg_list;
    std::vector<DistProcessConfig> m_phase2_proc_cfg_list;
    std::map<std::pair<int, int>, int> m_chiplet_to_machine;
};
/**
 * @}
 */