#pragma once

#include <iostream>

#include "CLI/CLI.hpp"
#include "global_define.h"

/**
 * @defgroup cmdline
 * @brief Command line parser.
 * @{
 */
/**
 * @brief Options from command line.
 */
class CmdLineOptions {
   public:
    /// modified on 2026-02-23 by loong
    /**
     * @brief Constructor.
     */
    CmdLineOptions()
        // : m_bench(), m_cwd(), m_timeout_threshold(5), m_err_rate_threshold(0.005), m_debug(false) {}
        : m_bench(), m_cwd(), m_timeout_threshold(5), m_debug(false),
          m_sync_tree(false), m_sync_tree_profile_window(50000),
          m_sync_tree_phase_cycles(1000000), m_sync_tree_fanout(4),
          m_sync_tree_base_overhead(1.0), m_sync_tree_cross_overhead(1.0),
          m_sync_tree_output("sync_tree_profile.txt"),
          m_sync_tree_locality_threshold(0.5), m_multi_noi(false), m_noi_workers(1),
          m_noi_partition_file("noi_domains.txt"), m_progress_period(REPORT_PERIOD) {}
    
    /// modified on 2026-02-23 by loong
    /**
     * @brief Read options from command line.
     * @param argc Number of argument.
     * @param argv String of argument.
     */
    int parse(int argc, const char* argv[]) {
        CLI::App app{"Lego Chiplet Simulator"};
        app.add_option("bench", m_bench, "Benchmark configuration file (.yml)")
            ->required()
            ->check(CLI::ExistingFile);
        app.add_option("-t,--timeout", m_timeout_threshold, "Time out threshold, in time of round.")
            ->check(CLI::PositiveNumber);
        // app.add_option("-e,--error", m_err_rate_threshold, "Error rate when quit simulation.");
        app.add_option("--cwd", m_cwd, "Woring directory for simulation.")
            ->check(CLI::ExistingPath);
        app.add_flag("--debug", m_debug, "Print debug information.");
        app.add_flag("--sync-tree", m_sync_tree,
                     "Enable communication-locality hierarchical GM-tree synchronization.");
        app.add_option("--sync-tree-static-leaf", m_static_leaf_file,
                       "Experimental: exact thread/x/y members of a disjoint static GM; disables profiling.")
            ->check(CLI::ExistingFile);
        app.add_option("--progress-period", m_progress_period,
                       "Target cycles between simlet progress reports; shorter intervals may release pending communication earlier.")
            ->check(CLI::Range(1, 1000000));
        app.add_option("--noi-workers", m_noi_workers,
                       "Popnet router workers (0: legacy RNG, 1: serial reference, >1: parallel).")
            ->check(CLI::Range(0, 256));
        app.add_option("--noi-partition-file", m_noi_partition_file,
                       "Versioned leaf-domain map shared with popnet.");
        app.add_flag("--multi-noi", m_multi_noi,
                     "Accepted for compatibility but ignored: sync-tree uses "
                     "one shared popnet for all GM commits.");
        app.add_option("--sync-tree-locality-threshold", m_sync_tree_locality_threshold,
                       "Max cross-domain traffic fraction; above it the workload is "
                       "treated as having no locality and a single flat GM is used.")
            ->check(CLI::Range(0.0, 1.0));
        app.add_option("--sync-tree-profile-window", m_sync_tree_profile_window,
                       "Profiling window length Delta-T-prof in target cycles; the first "
                       "window of each execution phase is observed before the GM tree "
                       "is (re)built.")
            ->check(CLI::PositiveNumber);
        app.add_option("--sync-tree-phase-cycles", m_sync_tree_phase_cycles,
                       "Target-cycle phase size for periodic tree rebuild checks.")
            ->check(CLI::PositiveNumber);
        app.add_option("--sync-tree-fanout", m_sync_tree_fanout,
                       "Maximum GM fanout used by the simple graph partitioner.")
            ->check(CLI::PositiveNumber);
        app.add_option("--sync-tree-base-overhead", m_sync_tree_base_overhead,
                       "Estimated cost of resolving an event at one GM.");
        app.add_option("--sync-tree-cross-overhead", m_sync_tree_cross_overhead,
                       "Estimated extra cost per GM-tree level for cross-domain events.");
        app.add_option("--sync-tree-output", m_sync_tree_output,
                       "Output file for GM-tree profiling and build statistics.");

        try {
            app.parse(argc, argv);
        } catch (const CLI::ParseError& e) {
            int ret = app.exit(e);
            exit(ret);
        }

        // The single-machine sync-tree runtime shares one global NoI/popnet
        // across all GMs. Keep parsing --multi-noi for old scripts, but never
        // allow it to spawn per-GM popnet processes.
        m_multi_noi = false;

        return 0;
    }

   public:
    /**
     * @brief Path of benchmark configuration yaml.
     */
    std::string m_bench;
    /**
     * @brief New working directory.
     */
    std::string m_cwd;

    /**
     * @brief Timeout threshold, in term of round.
     */
    long m_timeout_threshold;
    // /**
    //  * @brief Error rate threshold, used to quit iteration.
    //  */
    // double m_err_rate_threshold;

    /**
     * @brief Print debug information.
     */
    bool m_debug;

    std::string m_static_leaf_file;
    bool m_sync_tree;
    long m_sync_tree_profile_window;
    long m_sync_tree_phase_cycles;
    int m_sync_tree_fanout;
    double m_sync_tree_base_overhead;
    double m_sync_tree_cross_overhead;
    std::string m_sync_tree_output;
    double m_sync_tree_locality_threshold;
    bool m_multi_noi;
    int m_noi_workers;
    std::string m_noi_partition_file;
    unsigned long m_progress_period;
};
/**
 * @}
 */
