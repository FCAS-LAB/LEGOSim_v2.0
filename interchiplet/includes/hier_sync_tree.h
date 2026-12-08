#pragma once

#include <chrono>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "global_define.h"
#include "gm_runtime.h"

/**
 * @brief Active hierarchical GM synchronization tree (paper Section 5).
 *
 * The tree is built at runtime from profiled inter-chiplet communication
 * (Section 5.2, with a simple greedy partitioner instead of METIS) and then
 * takes part in the synchronization decision itself:
 *
 * - Every GM g keeps a local synchronization frontier L_t(g): for a leaf GM
 *   it is the minimum target simulation time of its member simlets
 *   (Equation 4); for a non-leaf GM it is the minimum over its children
 *   (Equation 5). Frozen simlets hold the frontier at their freeze time.
 * - A communication event (a network bench record between src and dst) is
 *   committed to the NoI as soon as its timestamp reaches the frontier of
 *   the lowest common ancestor GM of src and dst (Section 5.3), instead of
 *   waiting for the global (root) frontier as the centralized scheme does.
 * - Events still held back cap the simulation bound handed to the NoI, so
 *   the NoI never advances past an uncommitted event (causal safety,
 *   Theorem 4.1).
 *
 * Shared-memory slice assignment (Section 5.2.3) is not modeled.
 */
class HierSyncTree {
  public:
    HierSyncTree();

    void configure(bool enabled, long profile_window, long phase_cycles,
                   int fanout, double base_gm_overhead,
                   double cross_domain_overhead,
                   const std::string &output_file,
                   double locality_threshold);

    void installStaticLeaf(const std::string &path);
    void validateStaticCommand(const InterChiplet::SyncCommand &cmd) const;

    bool enabled() const { return m_enabled; }
    /**
     * @brief True when the GM tree is built and drives commit decisions.
     */
    bool active() const { return m_enabled && m_root >= 0; }

    /**
     * @brief Install the commit sink and enable the threaded GM runtime
     * (one thread + one mutex per GM, pipes in between). The sink is
     * invoked from the runtime's sink thread with committed events.
     */
    void setCommitSink(GmRuntime::CommitSink sink) {
        m_runtime.setCommitSink(sink);
        m_sink_set = true;
    }
    GmRuntime &runtime() { return m_runtime; }
    bool runtimeStarted() const { return m_runtime.started(); }

    /**
     * @brief Chiplet coordinates bound to a simlet thread; false when the
     * binding is not known yet.
     */
    bool memberCoords(int thread, long *x, long *y) const;
    bool threadFrozen(int thread) const;
    bool threadAlive(int thread) const;
    InterChiplet::InnerTimeType threadTime(int thread) const;

    /**
     * @brief Account one event committed by the GM runtime at a GM of the
     * given tree level. Events resolved at a leaf GM are intra-domain;
     * everything else counts as cross-domain.
     */
    void noteCommitAtLevel(int level, bool leaf,
                           InterChiplet::InnerTimeType time);

    /**
     * @brief Account one event withdrawn by the all-freeze/exit fallback;
     * classified intra/cross by the leaf-ness of its LCA GM.
     */
    void noteStolenCommit(const InterChiplet::AddrType &src,
                          const InterChiplet::AddrType &dst,
                          InterChiplet::InnerTimeType time);

    /**
     * @brief Account one record whose timestamp had to be lifted above the
     * NoI's current cycle to keep the NoI event queue causally ordered
     * (single-machine stability fallback; counted as timing error).
     */
    void noteLateClamp() { ++m_late_clamped; }

    /**
     * @brief Local synchronization frontier L_t(g) of GM @p gm_id: the
     * minimum target simulation time over all member simlets in that GM's
     * subtree (its coverage). This is the independent advance bound for the
     * domain configuration. The current shared-clock NoI does not use this
     * as an independent subnet clock. Returns -1 when the GM has no bound
     * members yet.
     */
    InterChiplet::InnerTimeType gmDomainFrontier(int gm_id) const;

    /**
     * @brief Register the number of simlet threads (phase-1 processes).
     */
    void setThreadCount(int thread_num);

    /**
     * @brief Observe a communication command: profile the communication
     * graph, learn the thread-to-chiplet binding and advance the issuing
     * simlet's target time. May trigger a (re)build of the GM tree.
     */
    void recordCommand(const InterChiplet::SyncCommand &cmd);

    /**
     * @brief Advance the target simulation time of one simlet thread
     * (monotonic). Called on every CYCLE report and thread release.
     */
    void updateThreadCycle(int thread, InterChiplet::InnerTimeType cycle);

    /**
     * @brief Remove an exited simlet thread from all frontiers.
     */
    void markThreadExited(int thread);

    /**
     * @brief Mark a simlet thread frozen/released. Frozen simlets have
     * handed their blocking event to the GM/NoI, so (matching the
     * centralized scheme) they no longer bound the synchronization
     * frontier; the NoI advance bound protects causality instead.
     */
    void setThreadFrozen(int thread, bool frozen, bool network_wait = false);

    // Profiling only: a plain network wait cannot finish before the latest
    // NoI completion boundary. Commit/frontier timestamps remain unchanged.
    void noteNetworkProgress(InterChiplet::InnerTimeType cycle);

    /**
     * @brief L_t(g) of the lowest common ancestor GM of src and dst.
     * Falls back to the global (root) frontier for unknown members.
     */
    InterChiplet::InnerTimeType frontierFor(
        const InterChiplet::AddrType &src,
        const InterChiplet::AddrType &dst) const;

    /**
     * @brief Frontier check at the LCA GM: true when the event timestamp
     * has reached L_t(LCA(src, dst)) and can be safely committed.
     */
    bool canCommit(const InterChiplet::AddrType &src,
                   const InterChiplet::AddrType &dst,
                   InterChiplet::InnerTimeType time) const;

    /**
     * @brief Account one committed event (resolution level, early-commit).
     */
    void noteCommit(const InterChiplet::AddrType &src,
                    const InterChiplet::AddrType &dst,
                    InterChiplet::InnerTimeType time);

    void setPartitionOutput(const std::string &path) { m_partition_file = path; }
    void finish();

  private:
    struct Node {
        int id;
        int parent;
        int level;
        std::vector<int> children;
        std::vector<std::string> members;
    };

    typedef std::pair<std::string, std::string> EdgeKey;

    std::string addrKey(const InterChiplet::AddrType &addr) const;
    EdgeKey edgeKey(const std::string &a, const std::string &b) const;
    long commandWeight(const InterChiplet::SyncCommand &cmd) const;
    InterChiplet::InnerTimeType progressCycle() const;
    InterChiplet::InnerTimeType profileFrontierCycle() const;
    /// Pure predicate: a phase-boundary window has elapsed and this phase
    /// has not been handled yet (ignores whether new events were observed).
    bool phaseRebuildDue() const;
    /// Decide and act at a phase boundary: rebuild if new events were
    /// observed, otherwise record a skip and mark the phase handled so the
    /// tree structure (and its GM threads) are left untouched.
    void maybeRebuild(const char *reason);
    void rebuild(const char *reason);
    long currentProfilePhase() const;
    InterChiplet::InnerTimeType profileWindowStart(long phase) const;
    InterChiplet::InnerTimeType profileWindowEnd(long phase) const;
    bool inProfileWindow(InterChiplet::InnerTimeType cycle) const;
    void buildCandidateTree(const std::vector<std::string> &members,
                            std::vector<Node> &nodes,
                            std::map<std::string, int> &leaf,
                            int &root, bool &flat,
                            double &cut_ratio) const;
    int buildRecursiveInto(const std::vector<std::string> &members, int level,
                           int parent, std::vector<Node> &nodes,
                           std::map<std::string, int> &leaf) const;
    bool sameTreeStructure(const std::vector<Node> &nodes, int root) const;
    std::vector<std::vector<std::string> > partition(
        const std::vector<std::string> &members) const;
    double profileCoverage(const std::vector<std::string> &members) const;
    long trafficBetween(const std::string &a, const std::string &b) const;
    long trafficBetweenSets(const std::vector<std::string> &a,
                            const std::vector<std::string> &b) const;
    void bindThread(const std::string &member, int thread);
    int leafFor(const std::string &member) const;
    int lca(int a, int b) const;
    int depth(int node) const;
    /**
     * @brief L_t(g): minimum target time over all simlets in g's subtree,
     * folded with the conservative minimum of unbound live threads.
     */
    InterChiplet::InnerTimeType nodeFrontier(int node) const;
    InterChiplet::InnerTimeType subtreeMemberMin(int node) const;
    InterChiplet::InnerTimeType unboundThreadMin() const;
    InterChiplet::InnerTimeType globalFrontier() const;
    void resetTree();
    void dump() const;
    void publishPartition() const;
    std::string m_partition_file;

  private:
    bool m_static_leaf = false;
    bool m_enabled;
    long m_profile_window;
    long m_phase_cycles;
    int m_fanout;
    double m_base_gm_overhead;
    double m_cross_domain_overhead;
    std::string m_output_file;
    /**
     * @brief Maximum tolerated cross-domain traffic fraction of the
     * top-level partition. Above it the profiled workload is considered
     * to have no communication locality and a single flat GM is used.
     */
    double m_locality_threshold;

    // Communication graph profiled during the observation window.
    std::set<std::string> m_members;
    std::map<EdgeKey, long> m_profile_weight;
    std::vector<Node> m_nodes;
    std::map<std::string, int> m_leaf;
    int m_root;

    // Simlet thread state: target time, liveness, freeze and binding.
    std::vector<InterChiplet::InnerTimeType> m_thread_time;
    std::vector<char> m_thread_alive;
    std::vector<char> m_thread_frozen;
    std::vector<char> m_thread_network_wait;
    InterChiplet::InnerTimeType m_network_progress;
    std::vector<std::string> m_thread_member;
    std::map<std::string, int> m_member_thread;

    // Profiling statistics.
    long m_event_count;
    long m_profiled_event_count;
    // Phase whose profile window is currently being accumulated. A window is
    // closed only after the global synchronization frontier passes its end.
    long m_profile_phase;
    // Largest target-simulation cycle observed so far; drives the
    // cycle-based Delta-T-prof window.
    InterChiplet::InnerTimeType m_current_cycle;
    // Execution-phase index (cycle / phase_cycles) of the latest build.
    long m_last_built_phase;
    long m_build_count;
    long m_skipped_rebuilds;  ///< phase boundaries crossed with no new events.
    long m_cross_domain_events;
    long m_local_leaf_events;
    long m_root_resolved_events;
    // Events counted in m_event_count but not classified: observed before the
    // first tree existed, or with an endpoint not yet in the current tree.
    long m_unclassified_events;
    long m_total_lca_depth;
    long m_total_tree_height;
    double m_estimated_gm_overhead;
    double m_profile_ms;
    double m_build_ms;

    /**
     * @brief One profiling + (re)build episode of the GM tree.
     */
    struct BuildRecord {
        int index;
        long phase;
        InterChiplet::InnerTimeType profile_start_cycle;
        InterChiplet::InnerTimeType profile_end_cycle;
        std::string reason;
        long profiled_events;  ///< comm events observed since last build.
        double profile_ms;     ///< profiling overhead since last build.
        double build_ms;       ///< partition + tree construction + thread respawn.
        double cut_ratio;
        double coverage;
        bool flat;
        int gm_count;
        int height;
        std::vector<std::pair<EdgeKey, long> > profile_graph;
        std::vector<Node> partition_nodes;
    };

    /**
     * @brief One profiling window that completed without communication
     * events. The existing tree is kept and rebuild overhead is zero.
     */
    struct SkipRecord {
        int index;
        long phase;
        InterChiplet::InnerTimeType profile_start_cycle;
        InterChiplet::InnerTimeType profile_end_cycle;
        std::string reason;
        long profiled_events;
        double profile_ms;
        double build_ms;
        std::string action;
        std::vector<std::pair<EdgeKey, long> > profile_graph;
        std::vector<Node> partition_nodes;
    };

    // Commit statistics of the active synchronization path.
    long m_committed_events;
    long m_early_commits;
    std::map<int, long> m_commit_level_count;
    long m_commit_intra;     ///< committed at a leaf GM (intra-domain).
    long m_commit_cross;     ///< committed above leaf level (cross-domain).
    long m_fallback_commits; ///< withdrawn by the all-freeze/exit fallback.
    std::vector<BuildRecord> m_build_records;
    std::vector<SkipRecord> m_skip_records;
    double m_last_profile_ms_snapshot;

    // Locality decision of the latest build.
    long m_flat_builds;
    bool m_flat_tree;
    double m_last_cut_ratio;

    // Records lifted above the NoI clock to preserve its event ordering.
    long m_late_clamped;

    // Threaded GM hierarchy (started after the first tree build).
    GmRuntime m_runtime;
    bool m_sink_set;
};
