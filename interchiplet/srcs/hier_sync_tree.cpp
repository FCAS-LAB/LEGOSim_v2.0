#include "hier_sync_tree.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <stdexcept>

static const InterChiplet::InnerTimeType HST_INF =
    std::numeric_limits<InterChiplet::InnerTimeType>::max();
// Tolerance for double comparison of simulation timestamps.
static const InterChiplet::InnerTimeType HST_EPS = 1e-9;

static long logLong(double value) { return static_cast<long>(value); }

HierSyncTree::HierSyncTree()
    : m_enabled(false), m_profile_window(50000), m_phase_cycles(1000000),
      m_fanout(4), m_base_gm_overhead(1.0), m_cross_domain_overhead(1.0),
      m_output_file("sync_tree_profile.txt"), m_locality_threshold(0.5),
      m_root(-1), m_network_progress(0.0), m_event_count(0), m_profiled_event_count(0),
      m_profile_phase(-1), m_current_cycle(0.0), m_last_built_phase(-1),
      m_build_count(0), m_skipped_rebuilds(0), m_cross_domain_events(0),
      m_local_leaf_events(0), m_root_resolved_events(0),
      m_unclassified_events(0), m_total_lca_depth(0),
      m_total_tree_height(0), m_estimated_gm_overhead(0.0), m_profile_ms(0.0),
      m_build_ms(0.0), m_committed_events(0), m_early_commits(0),
      m_flat_builds(0), m_flat_tree(false), m_last_cut_ratio(0.0),
      m_commit_intra(0), m_commit_cross(0), m_fallback_commits(0),
      m_last_profile_ms_snapshot(0.0), m_late_clamped(0),
      m_sink_set(false) {}

// A static leaf has all member bindings before the first command. No sample
// window/rebuild is used; the root coordinator owns the disjoint leaf plan.
void HierSyncTree::installStaticLeaf(const std::string &path) {
    if (!m_enabled || !m_sink_set || m_root>=0) throw std::runtime_error("static leaf requires an idle enabled GM");
    std::ifstream input(path);int thread;long x,y;std::set<int> threads;
    while(input>>thread>>x>>y) {
        std::string member=std::to_string(x)+","+std::to_string(y);
        if(thread<0 || thread>=int(m_thread_time.size()) || x<0 || y<0 ||
           !threads.insert(thread).second || !m_members.insert(member).second)
            throw std::runtime_error("invalid or duplicate static member");
        bindThread(member,thread);
    }
    if(!input.eof() || threads.size()!=m_thread_time.size())
        throw std::runtime_error("static leaf must declare every simlet exactly once");
    m_static_leaf=true;m_root=0;m_flat_tree=true;
    std::vector<std::string> members(m_members.begin(),m_members.end());
    m_nodes.push_back(Node{0,-1,0,{},members});
    for(const auto &member:members) m_leaf[member]=0;
    GmRuntime::TopoNode node;node.id=0;node.parent=-1;node.level=0;node.members=members;
    std::map<std::string,double> times;std::map<std::string,char> frozen;
    for(const auto &member:members){times[member]=0;frozen[member]=0;}
    m_runtime.start({node},0,times,frozen,0);
    publishPartition();
}

void HierSyncTree::validateStaticCommand(const InterChiplet::SyncCommand &cmd) const {
    if(!m_static_leaf || cmd.m_type==InterChiplet::SC_CYCLE) return;
    if(cmd.m_type!=InterChiplet::SC_SEND && cmd.m_type!=InterChiplet::SC_RECEIVE &&
       cmd.m_type!=InterChiplet::SC_READ && cmd.m_type!=InterChiplet::SC_WRITE)
        throw std::runtime_error("static disjoint leaves support point-to-point commands only");
    if(!m_members.count(addrKey(cmd.m_src)) || !m_members.count(addrKey(cmd.m_dst)))
        throw std::runtime_error("cross-domain command in a resource-disjoint static leaf");
    if(cmd.m_desc!=0)throw std::runtime_error("static disjoint leaves reject special protocols");
    const bool receiver=cmd.m_type==InterChiplet::SC_READ || cmd.m_type==InterChiplet::SC_RECEIVE;
    if(cmd.m_src_thread_id<0 || cmd.m_src_thread_id>=int(m_thread_member.size()) ||
       m_thread_member[cmd.m_src_thread_id]!=addrKey(receiver?cmd.m_dst:cmd.m_src))
        throw std::runtime_error("static command issuer does not match declared chiplet");
}

bool HierSyncTree::memberCoords(int thread, long *x, long *y) const {
    if (thread < 0 || thread >= static_cast<int>(m_thread_member.size()))
        return false;
    const std::string &member = m_thread_member[thread];
    if (member.empty()) return false;
    return sscanf(member.c_str(), "%ld,%ld", x, y) == 2;
}

bool HierSyncTree::threadFrozen(int thread) const {
    if (thread < 0 || thread >= static_cast<int>(m_thread_frozen.size()))
        return false;
    return m_thread_frozen[thread] != 0;
}

bool HierSyncTree::threadAlive(int thread) const {
    if (thread < 0 || thread >= static_cast<int>(m_thread_alive.size()))
        return true;
    return m_thread_alive[thread] != 0;
}

InterChiplet::InnerTimeType HierSyncTree::threadTime(int thread) const {
    if (thread < 0 || thread >= static_cast<int>(m_thread_time.size()))
        return 0.0;
    return m_thread_time[thread];
}

InterChiplet::InnerTimeType HierSyncTree::gmDomainFrontier(int gm_id) const {
    if (gm_id < 0 || gm_id >= static_cast<int>(m_nodes.size())) return -1.0;
    // A node stores the full member set of its subtree (its coverage).
    const std::vector<std::string> &members = m_nodes[gm_id].members;
    InterChiplet::InnerTimeType frontier = -1.0;
    for (std::size_t i = 0; i < members.size(); ++i) {
        std::map<std::string, int>::const_iterator it =
            m_member_thread.find(members[i]);
        if (it == m_member_thread.end()) continue;
        int thread = it->second;
        if (thread < 0 || thread >= static_cast<int>(m_thread_time.size()))
            continue;
        // Frozen simlets contribute their freeze cycle (their target time),
        // which correctly bounds the NoI: a packet of this domain must not
        // be advanced past the earliest point any member could still inject.
        InterChiplet::InnerTimeType t = m_thread_time[thread];
        if (frontier < 0 || t < frontier) frontier = t;
    }
    return frontier;
}

void HierSyncTree::noteCommitAtLevel(int level, bool leaf,
                                     InterChiplet::InnerTimeType time) {
    ++m_committed_events;
    ++m_commit_level_count[level];
    if (leaf) {
        ++m_commit_intra;
    } else {
        ++m_commit_cross;
    }
    if (time > globalFrontier() + HST_EPS) ++m_early_commits;
}

void HierSyncTree::noteStolenCommit(const InterChiplet::AddrType &src,
                                    const InterChiplet::AddrType &dst,
                                    InterChiplet::InnerTimeType time) {
    ++m_committed_events;
    ++m_fallback_commits;
    int src_leaf = leafFor(addrKey(src));
    int dst_leaf = leafFor(addrKey(dst));
    bool leaf = false;
    int level = 0;
    if (src_leaf >= 0 && dst_leaf >= 0) {
        int ancestor = lca(src_leaf, dst_leaf);
        leaf = m_nodes[ancestor].children.empty();
        level = m_nodes[ancestor].level;
    }
    ++m_commit_level_count[level];
    if (leaf) {
        ++m_commit_intra;
    } else {
        ++m_commit_cross;
    }
    (void)time;
}

void HierSyncTree::configure(bool enabled, long profile_window,
                             long phase_cycles, int fanout,
                             double base_gm_overhead,
                             double cross_domain_overhead,
                             const std::string &output_file,
                             double locality_threshold) {
    m_enabled = enabled;
    if (profile_window > 0) m_profile_window = profile_window;
    if (phase_cycles > 0) m_phase_cycles = phase_cycles;
    if (fanout > 1) m_fanout = fanout;
    if (base_gm_overhead >= 0.0) m_base_gm_overhead = base_gm_overhead;
    if (cross_domain_overhead >= 0.0)
        m_cross_domain_overhead = cross_domain_overhead;
    if (!output_file.empty()) m_output_file = output_file;
    if (locality_threshold > 0.0 && locality_threshold <= 1.0)
        m_locality_threshold = locality_threshold;
}

void HierSyncTree::setThreadCount(int thread_num) {
    if (thread_num <= 0) return;
    m_thread_time.assign(thread_num, 0.0);
    m_thread_alive.assign(thread_num, 1);
    m_thread_frozen.assign(thread_num, 0);
    m_thread_network_wait.assign(thread_num, 0);
    m_network_progress = 0.0;
    m_thread_member.assign(thread_num, std::string());
}

void HierSyncTree::updateThreadCycle(int thread,
                                     InterChiplet::InnerTimeType cycle) {
    if (thread < 0 || thread >= static_cast<int>(m_thread_time.size())) return;
    if (cycle > m_thread_time[thread]) m_thread_time[thread] = cycle;
    if (cycle > m_current_cycle) m_current_cycle = cycle;
    // Progress reports drive the Delta-T-prof window too: phase boundaries
    // must trigger a rebuild even during long communication-free stretches.
    if (m_enabled) maybeRebuild(m_root < 0 ? "initial" : "periodic");
}

void HierSyncTree::markThreadExited(int thread) {
    if (thread < 0 || thread >= static_cast<int>(m_thread_alive.size())) return;
    m_thread_alive[thread] = 0;
}

void HierSyncTree::setThreadFrozen(int thread, bool frozen, bool network_wait) {
    if (thread < 0 || thread >= static_cast<int>(m_thread_frozen.size()))
        return;
    m_thread_frozen[thread] = frozen ? 1 : 0;
    m_thread_network_wait[thread] = frozen && network_wait;
}

void HierSyncTree::noteNetworkProgress(InterChiplet::InnerTimeType cycle) {
    m_network_progress = std::max(m_network_progress, cycle);
    if (m_enabled) maybeRebuild(m_root < 0 ? "initial" : "periodic");
}

void HierSyncTree::bindThread(const std::string &member, int thread) {
    if (thread < 0 || thread >= static_cast<int>(m_thread_member.size()))
        return;
    if (!m_thread_member[thread].empty()) return;
    if (m_member_thread.find(member) != m_member_thread.end()) return;
    m_thread_member[thread] = member;
    m_member_thread[member] = thread;
}

std::string HierSyncTree::addrKey(const InterChiplet::AddrType &addr) const {
    if (addr.size() < 2 || UNSPECIFIED_ADDR(addr)) return "unknown";
    return std::to_string(DIM_X(addr)) + "," + std::to_string(DIM_Y(addr));
}

HierSyncTree::EdgeKey HierSyncTree::edgeKey(const std::string &a,
                                            const std::string &b) const {
    return a < b ? EdgeKey(a, b) : EdgeKey(b, a);
}

long HierSyncTree::commandWeight(const InterChiplet::SyncCommand &cmd) const {
    if (cmd.m_pac_size > 0) return cmd.m_pac_size;
    if (cmd.m_nbytes > 0) return cmd.m_nbytes;
    return 1;
}

void HierSyncTree::recordCommand(const InterChiplet::SyncCommand &cmd) {
    if (!m_enabled) return;
    if (cmd.m_type == InterChiplet::SC_CYCLE) {
        updateThreadCycle(cmd.m_src_thread_id, cmd.m_cycle1);
        return;
    }
    if (cmd.m_type != InterChiplet::SC_SEND &&
        cmd.m_type != InterChiplet::SC_RECEIVE &&
        cmd.m_type != InterChiplet::SC_READ &&
        cmd.m_type != InterChiplet::SC_WRITE &&
        cmd.m_type != InterChiplet::SC_BARRIER &&
        cmd.m_type != InterChiplet::SC_LOCK &&
        cmd.m_type != InterChiplet::SC_UNLOCK &&
        cmd.m_type != InterChiplet::SC_LAUNCH &&
        cmd.m_type != InterChiplet::SC_WAITLAUNCH) {
        return;
    }

    std::string src = addrKey(cmd.m_src);
    std::string dst = addrKey(cmd.m_dst);

    // Learn which chiplet address the issuing thread simulates: RECEIVE,
    // READ and WAITLAUNCH are issued by the destination side, the other
    // commands by the source side.
    bool issued_by_dst = (cmd.m_type == InterChiplet::SC_RECEIVE ||
                          cmd.m_type == InterChiplet::SC_READ ||
                          cmd.m_type == InterChiplet::SC_WAITLAUNCH);
    const std::string &issuer = issued_by_dst ? dst : src;
    if (issuer != "unknown") bindThread(issuer, cmd.m_src_thread_id);

    // The command timestamp is only meaningful for READ/WRITE (see
    // parseCmd); use it to advance the issuer's target time. Do not call
    // updateThreadCycle() here: a communication command at the end of a
    // profile window must be sampled before maybeRebuild() closes the window.
    if (cmd.m_type == InterChiplet::SC_READ ||
        cmd.m_type == InterChiplet::SC_WRITE) {
        int thread = cmd.m_src_thread_id;
        if (thread >= 0 && thread < static_cast<int>(m_thread_time.size())) {
            if (cmd.m_cycle1 > m_thread_time[thread])
                m_thread_time[thread] = cmd.m_cycle1;
            if (cmd.m_cycle1 > m_current_cycle) m_current_cycle = cmd.m_cycle1;
        }
    }

    if (src == "unknown" || dst == "unknown" || src == dst) return;

    // Only write-side network records are eventually submitted to Popnet.
    // READ/RECEIVE/SEND are synchronization/data movement book-keeping and
    // must not affect profile weights or event/local/cross statistics.
    if (cmd.m_type != InterChiplet::SC_WRITE) return;

    m_members.insert(src);
    m_members.insert(dst);
    ++m_event_count;

    InterChiplet::InnerTimeType profile_cycle =
        cmd.m_cycle1 > 0 ? cmd.m_cycle1 : progressCycle();
    long event_phase = m_phase_cycles > 0
                           ? static_cast<long>(profile_cycle / m_phase_cycles)
                           : 0;
    bool profile_event = false;
    if (!m_static_leaf && inProfileWindow(profile_cycle)) {
        if (m_profile_phase < 0) m_profile_phase = event_phase;
        profile_event = event_phase == m_profile_phase;
    }
    if (profile_event) {
        const auto start = std::chrono::steady_clock::now();
        m_profile_weight[edgeKey(src, dst)] += commandWeight(cmd);
        ++m_profiled_event_count;
        const auto end = std::chrono::steady_clock::now();
        m_profile_ms +=
            std::chrono::duration<double, std::milli>(end - start).count();
    }

    // Classify the event by where it resolves in the CURRENT tree. The
    // three reported categories satisfy:
    //   events = local_leaf_events + cross_domain_events + unclassified_events
    // and root_resolved_events is a SUBSET of cross_domain_events (the cross
    // events whose LCA is the root GM), NOT a fourth disjoint bucket.
    // Unclassified = events seen during a profile window, before the first
    // tree was built (m_root < 0), or whose endpoint is not yet a member of
    // the current tree. Profile-window events train the next tree and must
    // not be charged as intra/cross-domain runtime synchronization events.
    int src_leaf = m_root >= 0 ? leafFor(src) : -1;
    int dst_leaf = m_root >= 0 ? leafFor(dst) : -1;
    if (profile_event) {
        ++m_unclassified_events;
    } else if (src_leaf >= 0 && dst_leaf >= 0) {
        int ancestor = lca(src_leaf, dst_leaf);
        int resolve_depth = depth(ancestor) - depth(m_root);
        if (src_leaf == dst_leaf) {
            ++m_local_leaf_events;
            m_estimated_gm_overhead += m_base_gm_overhead;
        } else {
            ++m_cross_domain_events;
            m_total_lca_depth += resolve_depth;
            if (ancestor == m_root) ++m_root_resolved_events;
            m_estimated_gm_overhead +=
                m_base_gm_overhead + resolve_depth * m_cross_domain_overhead;
        }
    } else {
        ++m_unclassified_events;
    }

    maybeRebuild(m_root < 0 ? "initial" : "periodic");
}

InterChiplet::InnerTimeType HierSyncTree::progressCycle() const {
    // Global simulation progress: the slowest live thread's target time
    // among threads that still constrain the frontier. Frozen threads have
    // handed their blocking event to GM/NoI, so they must not pin phase
    // rebuild progress at the freeze point.
    InterChiplet::InnerTimeType progress = -1.0;
    for (std::size_t i = 0; i < m_thread_time.size(); ++i) {
        if (!m_thread_alive[i] || m_thread_frozen[i]) continue;
        if (progress < 0 || m_thread_time[i] < progress)
            progress = m_thread_time[i];
    }
    return progress < 0 ? m_current_cycle : progress;
}

InterChiplet::InnerTimeType HierSyncTree::profileFrontierCycle() const {
    // Include every live simlet, including frozen ones. A plain READ/WRITE
    // already waiting on the NoI cannot wake before its current completion
    // boundary, so its profiling lower bound can follow that boundary. Pipe,
    // lock and other waits retain their original freeze time. This does not
    // change event submission, GM frontiers, or simulated thread timestamps.
    InterChiplet::InnerTimeType frontier = -1.0;
    for (std::size_t i = 0; i < m_thread_time.size(); ++i) {
        if (!m_thread_alive[i]) continue;
        InterChiplet::InnerTimeType time = m_thread_time[i];
        if (m_thread_frozen[i] && m_thread_network_wait[i])
            time = std::max(time, m_network_progress);
        if (frontier < 0 || time < frontier) frontier = time;
    }
    return frontier < 0 ? m_current_cycle : frontier;
}

bool HierSyncTree::phaseRebuildDue() const {
    // Delta-T-prof is expressed in target cycles, like the execution phase
    // delta: the first m_profile_window cycles of every phase form the
    // observation window, and the tree is (re)built once the window of the
    // current phase has elapsed (at most one rebuild per phase).
    InterChiplet::InnerTimeType progress = profileFrontierCycle();
    if (m_profile_phase >= 0 && m_profiled_event_count > 0) {
        return progress >= profileWindowEnd(m_profile_phase);
    }
    if (m_root < 0) return false;
    if (m_phase_cycles <= 0) return false;
    long phase = static_cast<long>(progress / m_phase_cycles);
    if (phase <= m_last_built_phase) return false;
    return progress >=
           phase * static_cast<double>(m_phase_cycles) + m_profile_window;
}

long HierSyncTree::currentProfilePhase() const {
    if (m_phase_cycles <= 0) return 0;
    if (m_profile_phase >= 0 && m_profiled_event_count > 0)
        return m_profile_phase;
    InterChiplet::InnerTimeType progress = profileFrontierCycle();
    return static_cast<long>(progress / m_phase_cycles);
}

InterChiplet::InnerTimeType HierSyncTree::profileWindowStart(long phase) const {
    return phase * static_cast<double>(m_phase_cycles);
}

InterChiplet::InnerTimeType HierSyncTree::profileWindowEnd(long phase) const {
    return profileWindowStart(phase) + m_profile_window;
}

bool HierSyncTree::inProfileWindow(InterChiplet::InnerTimeType cycle) const {
    if (m_phase_cycles <= 0) return false;
    if (cycle < 0) cycle = progressCycle();
    long phase = static_cast<long>(cycle / m_phase_cycles);
    if (phase <= m_last_built_phase) return false;
    return cycle >= profileWindowStart(phase) && cycle <= profileWindowEnd(phase);
}

void HierSyncTree::maybeRebuild(const char *reason) {
    if (m_static_leaf || !phaseRebuildDue()) return;
    // If this phase's profiling window saw no communication events, keep the
    // existing tree and charge zero rebuild overhead. CYCLE progress marks the
    // phase as handled so the next profile starts at the next phase boundary.
    if (m_profiled_event_count == 0) {
        if (m_root < 0) return;
        ++m_skipped_rebuilds;
        long phase = currentProfilePhase();
        m_last_built_phase = phase;
        SkipRecord record;
        record.index = static_cast<int>(m_skipped_rebuilds);
        record.phase = phase;
        record.profile_start_cycle = profileWindowStart(phase);
        record.profile_end_cycle = profileWindowEnd(phase);
        record.reason = reason ? reason : "periodic";
        record.profiled_events = 0;
        record.profile_ms = m_profile_ms - m_last_profile_ms_snapshot;
        record.build_ms = 0.0;
        record.action = "no_events";
        m_skip_records.push_back(record);
        m_last_profile_ms_snapshot = m_profile_ms;
        m_profile_weight.clear();
        m_profile_phase = -1;
        std::cout << "[sync-tree] skip profile phase " << phase
                  << " window=[" << logLong(record.profile_start_cycle) << ","
                  << logLong(record.profile_end_cycle) << "]"
                  << " (" << record.reason
                  << "): no events, keep previous tree" << std::endl;
        return;
    }
    rebuild(reason);
}

void HierSyncTree::rebuild(const char *reason) {
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::string> members(m_members.begin(), m_members.end());
    std::vector<Node> candidate_nodes;
    std::map<std::string, int> candidate_leaf;
    int candidate_root = -1;
    bool candidate_flat = false;
    double candidate_cut_ratio = 0.0;
    buildCandidateTree(members, candidate_nodes, candidate_leaf, candidate_root,
                       candidate_flat, candidate_cut_ratio);

    long phase = currentProfilePhase();
    double profile_delta_ms = m_profile_ms - m_last_profile_ms_snapshot;

    if (m_root >= 0 && sameTreeStructure(candidate_nodes, candidate_root)) {
        ++m_skipped_rebuilds;
        m_last_built_phase = phase;
        m_flat_tree = candidate_flat;
        m_last_cut_ratio = candidate_cut_ratio;
        SkipRecord record;
        record.index = static_cast<int>(m_skipped_rebuilds);
        record.phase = phase;
        record.profile_start_cycle = profileWindowStart(phase);
        record.profile_end_cycle = profileWindowEnd(phase);
        record.reason = reason ? reason : "periodic";
        record.profiled_events = m_profiled_event_count;
        record.profile_ms = profile_delta_ms;
        record.build_ms = 0.0;
        record.action = "same_tree_structure";
        for (std::map<EdgeKey, long>::const_iterator it = m_profile_weight.begin();
             it != m_profile_weight.end(); ++it)
            record.profile_graph.push_back(*it);
        record.partition_nodes = candidate_nodes;
        m_skip_records.push_back(record);
        m_last_profile_ms_snapshot = m_profile_ms;
        m_profile_weight.clear();
        m_profiled_event_count = 0;
        m_profile_phase = -1;
        std::cout << "[sync-tree] skip profile phase " << phase
                  << " window=[" << logLong(record.profile_start_cycle) << ","
                  << logLong(record.profile_end_cycle) << "] (" << record.reason
                  << "): tree unchanged, keep previous GM runtime" << std::endl;
        return;
    }

    m_nodes = candidate_nodes;
    m_leaf = candidate_leaf;
    m_root = candidate_root;
    m_flat_tree = candidate_flat;
    m_last_cut_ratio = candidate_cut_ratio;
    if (m_flat_tree) ++m_flat_builds;
    m_last_built_phase = phase;
    ++m_build_count;

    int height = 0;
    for (std::size_t i = 0; i < m_nodes.size(); ++i)
        height = std::max(height, depth(static_cast<int>(i)));
    m_total_tree_height += height;

    const auto end = std::chrono::steady_clock::now();
    double this_build_ms =
        std::chrono::duration<double, std::milli>(end - start).count();
    m_build_ms += this_build_ms;
    // Per-episode profiling/build overhead (Experiment 1).
    BuildRecord record;
    record.index = static_cast<int>(m_build_count);
    record.phase = phase;
    record.profile_start_cycle = profileWindowStart(phase);
    record.profile_end_cycle = profileWindowEnd(phase);
    record.reason = reason ? reason : "periodic";
    record.profiled_events = m_profiled_event_count;
    record.profile_ms = profile_delta_ms;
    record.build_ms = this_build_ms;  // thread respawn time added below
    record.cut_ratio = m_last_cut_ratio;
    record.coverage = profileCoverage(members);
    record.flat = m_flat_tree;
    record.gm_count = static_cast<int>(m_nodes.size());
    record.height = height;
    for (std::map<EdgeKey, long>::const_iterator it = m_profile_weight.begin();
         it != m_profile_weight.end(); ++it)
        record.profile_graph.push_back(*it);
    record.partition_nodes = candidate_nodes;
    std::cout << "[sync-tree] rebuild #" << m_build_count << " (" << reason
              << ") phase " << phase << " window=["
              << logLong(record.profile_start_cycle) << ","
              << logLong(record.profile_end_cycle)
              << "]: members=" << m_members.size() << ", GMs="
              << m_nodes.size() << ", height=" << height << ", cut_ratio="
              << m_last_cut_ratio
              << (m_flat_tree ? " -> weak locality, single flat GM" : "")
              << std::endl;
    m_last_profile_ms_snapshot = m_profile_ms;

    // Spawn (or respawn) one thread + mailbox pipe per GM. Seed the leaf
    // member clocks with the current per-thread target times.
    if (m_sink_set) {
        const auto respawn_start = std::chrono::steady_clock::now();
        std::vector<GmRuntime::TopoNode> topo;
        for (std::size_t i = 0; i < m_nodes.size(); ++i) {
            GmRuntime::TopoNode node;
            node.id = m_nodes[i].id;
            node.parent = m_nodes[i].parent;
            node.level = m_nodes[i].level;
            node.children = m_nodes[i].children;
            node.members = m_nodes[i].members;
            topo.push_back(node);
        }
        std::map<std::string, double> time_seed;
        std::map<std::string, char> frozen_seed;
        for (std::map<std::string, int>::const_iterator it =
                 m_member_thread.begin();
             it != m_member_thread.end(); ++it) {
            time_seed[it->first] = m_thread_time[it->second];
            frozen_seed[it->first] =
                m_thread_frozen[it->second] ||
                !m_thread_alive[it->second];
        }
        // Attribute this generation's profiling time (the per-event graph
        // construction done during the window that produced this tree) to
        // the new tree's root GM, so profiling-induced GM busy is counted
        // in utilization (Issue 3).
        m_runtime.start(topo, m_root, time_seed, frozen_seed,
                        record.profile_ms);
        const auto respawn_end = std::chrono::steady_clock::now();
        double respawn_ms = std::chrono::duration<double, std::milli>(
                                respawn_end - respawn_start)
                                .count();
        record.build_ms += respawn_ms;
        m_build_ms += respawn_ms;
    }
    publishPartition();
    m_build_records.push_back(record);
    m_profile_weight.clear();
    m_profiled_event_count = 0;
    m_profile_phase = -1;
}

void HierSyncTree::buildCandidateTree(const std::vector<std::string> &members,
                                      std::vector<Node> &nodes,
                                      std::map<std::string, int> &leaf,
                                      int &root, bool &flat,
                                      double &cut_ratio) const {
    nodes.clear();
    leaf.clear();
    root = -1;
    flat = false;
    cut_ratio = 0.0;

    // Locality check: when the profiled traffic shows no clear communication
    // locality (the best top-level partition cuts at least the threshold), a
    // hierarchy cannot localize synchronization. Fall back to a single flat GM.
    if (members.size() > static_cast<std::size_t>(m_fanout)) {
        std::vector<std::vector<std::string> > groups = partition(members);
        long total = 0;
        for (std::map<EdgeKey, long>::const_iterator it = m_profile_weight.begin();
             it != m_profile_weight.end(); ++it)
            total += it->second;
        long cut = 0;
        for (std::size_t i = 0; i < groups.size(); ++i)
            for (std::size_t j = i + 1; j < groups.size(); ++j)
                cut += trafficBetweenSets(groups[i], groups[j]);
        cut_ratio = total > 0 ? static_cast<double>(cut) / total : 1.0;
        // Sparse windows cannot establish locality for the unobserved members.
        // Use one conservative GM until a representative window is available.
        flat = profileCoverage(members) < 0.8 || cut_ratio >= m_locality_threshold;
    }

    if (flat) {
        int id = static_cast<int>(nodes.size());
        nodes.push_back(Node{id, -1, 0, std::vector<int>(), members});
        for (std::size_t i = 0; i < members.size(); ++i) leaf[members[i]] = id;
        root = id;
    } else {
        root = buildRecursiveInto(members, 0, -1, nodes, leaf);
    }
}

int HierSyncTree::buildRecursiveInto(const std::vector<std::string> &members,
                                     int level, int parent,
                                     std::vector<Node> &nodes,
                                     std::map<std::string, int> &leaf) const {
    int id = static_cast<int>(nodes.size());
    nodes.push_back(Node{id, parent, level, std::vector<int>(), members});
    if (members.size() <= static_cast<std::size_t>(m_fanout)) {
        for (std::size_t i = 0; i < members.size(); ++i) leaf[members[i]] = id;
        return id;
    }

    std::vector<std::vector<std::string> > groups = partition(members);
    if (groups.size() < 2) {
        for (std::size_t i = 0; i < members.size(); ++i) leaf[members[i]] = id;
        return id;
    }
    for (std::size_t i = 0; i < groups.size(); ++i) {
        int child = buildRecursiveInto(groups[i], level + 1, id, nodes, leaf);
        nodes[id].children.push_back(child);
    }
    return id;
}

bool HierSyncTree::sameTreeStructure(const std::vector<Node> &nodes,
                                     int root) const {
    if (root != m_root || nodes.size() != m_nodes.size()) return false;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Node &a = nodes[i];
        const Node &b = m_nodes[i];
        if (a.id != b.id || a.parent != b.parent || a.level != b.level)
            return false;
        if (a.children != b.children || a.members != b.members) return false;
    }
    return true;
}

std::vector<std::vector<std::string> > HierSyncTree::partition(
    const std::vector<std::string> &members) const {
    std::vector<std::string> ordered = members;
    std::sort(ordered.begin(), ordered.end(), [&](const std::string &a,
                                                  const std::string &b) {
        return trafficBetweenSets(std::vector<std::string>(1, a), members) >
               trafficBetweenSets(std::vector<std::string>(1, b), members);
    });

    // Do not create a GM that only owns one simlet. If the set cannot be split
    // into at least two groups with two members each, leave it as one leaf GM.
    int k = std::min(m_fanout, static_cast<int>(ordered.size() / 2));
    if (k < 2) return std::vector<std::vector<std::string> >(1, ordered);

    // Farthest-first seeding on the traffic metric: seed[0] is the
    // highest-traffic node, and every further seed minimizes its traffic to
    // the already-chosen seeds. This places one seed inside each distinct
    // communication community, so disjoint communicating groups (e.g. the
    // quadrant/row cliques of a locality phase) are recovered exactly instead
    // of being split by the previous strided seeding. When the profiled graph
    // has no clear community structure the seeds simply spread out and the
    // subsequent max-traffic assignment behaves like the old greedy.
    std::vector<int> seed(k, -1);
    std::vector<char> is_seed(ordered.size(), 0);
    seed[0] = 0;  // ordered[0] = highest total traffic
    is_seed[0] = 1;
    for (int s = 1; s < k; ++s) {
        int best = -1;
        long best_to_seeds = 0;
        for (std::size_t i = 0; i < ordered.size(); ++i) {
            if (is_seed[i]) continue;
            long to_seeds = 0;
            for (int t = 0; t < s; ++t)
                to_seeds += trafficBetween(ordered[i], ordered[seed[t]]);
            // Smallest traffic to existing seeds wins (farthest in the graph);
            // ties keep the higher-total-traffic node (earlier in order).
            if (best < 0 || to_seeds < best_to_seeds) {
                best_to_seeds = to_seeds;
                best = static_cast<int>(i);
            }
        }
        seed[s] = best;
        is_seed[best] = 1;
    }

    // Bound partition size: otherwise a star puts almost every member with
    // its hub and manufactures a tiny cut despite root-level communication.
    const std::size_t capacity = (ordered.size() + k - 1) / k;
    std::vector<std::vector<std::string> > groups(k);
    for (int g = 0; g < k; ++g) groups[g].push_back(ordered[seed[g]]);
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (is_seed[i]) continue;
        int best = -1;
        long best_weight = -1;
        for (int g = 0; g < k; ++g) {
            if (groups[g].size() >= capacity) continue;
            long w = trafficBetweenSets(std::vector<std::string>(1, ordered[i]),
                                        groups[g]);
            if (best < 0 || w > best_weight ||
                (w == best_weight && groups[g].size() < groups[best].size())) {
                best = g;
                best_weight = w;
            }
        }
        groups[best].push_back(ordered[i]);
    }
    return groups;
}

double HierSyncTree::profileCoverage(const std::vector<std::string> &members) const {
    std::set<std::string> observed;
    for (const auto &edge : m_profile_weight) {
        if (edge.second <= 0) continue;
        observed.insert(edge.first.first);
        observed.insert(edge.first.second);
    }
    std::size_t count = 0;
    for (const auto &member : members) count += observed.count(member);
    return members.empty() ? 0.0 : static_cast<double>(count) / members.size();
}

long HierSyncTree::trafficBetween(const std::string &a,
                                  const std::string &b) const {
    std::map<EdgeKey, long>::const_iterator it =
        m_profile_weight.find(edgeKey(a, b));
    return it == m_profile_weight.end() ? 0 : it->second;
}

long HierSyncTree::trafficBetweenSets(
    const std::vector<std::string> &a, const std::vector<std::string> &b) const {
    long total = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (std::size_t j = 0; j < b.size(); ++j)
            if (a[i] != b[j]) total += trafficBetween(a[i], b[j]);
    return total;
}

int HierSyncTree::leafFor(const std::string &member) const {
    std::map<std::string, int>::const_iterator it = m_leaf.find(member);
    return it == m_leaf.end() ? -1 : it->second;
}

int HierSyncTree::lca(int a, int b) const {
    std::set<int> ancestors;
    while (a >= 0) {
        ancestors.insert(a);
        a = m_nodes[a].parent;
    }
    while (b >= 0) {
        if (ancestors.find(b) != ancestors.end()) return b;
        b = m_nodes[b].parent;
    }
    return m_root;
}

int HierSyncTree::depth(int node) const {
    int d = 0;
    while (node >= 0 && m_nodes[node].parent >= 0) {
        ++d;
        node = m_nodes[node].parent;
    }
    return d;
}

InterChiplet::InnerTimeType HierSyncTree::subtreeMemberMin(int node) const {
    if (node < 0) return HST_INF;
    const Node &n = m_nodes[node];
    InterChiplet::InnerTimeType frontier = HST_INF;
    if (n.children.empty()) {
        // Leaf GM: Equation 4, min over member simlets' target times.
        for (std::size_t i = 0; i < n.members.size(); ++i) {
            std::map<std::string, int>::const_iterator it =
                m_member_thread.find(n.members[i]);
            if (it == m_member_thread.end()) return 0.0;  // unbound member
            int thread = it->second;
            if (!m_thread_alive[thread] || m_thread_frozen[thread]) continue;
            frontier = std::min(frontier, m_thread_time[thread]);
        }
    } else {
        // Non-leaf GM: Equation 5, min over child GM frontiers.
        for (std::size_t i = 0; i < n.children.size(); ++i)
            frontier = std::min(frontier, subtreeMemberMin(n.children[i]));
    }
    return frontier;
}

InterChiplet::InnerTimeType HierSyncTree::unboundThreadMin() const {
    InterChiplet::InnerTimeType frontier = HST_INF;
    for (std::size_t i = 0; i < m_thread_time.size(); ++i) {
        if (!m_thread_alive[i] || m_thread_frozen[i]) continue;
        if (m_thread_member[i].empty())
            frontier = std::min(frontier, m_thread_time[i]);
    }
    return frontier;
}

InterChiplet::InnerTimeType HierSyncTree::nodeFrontier(int node) const {
    // Threads whose chiplet binding is still unknown conservatively bound
    // every GM frontier; they vanish once their first command is seen.
    return std::min(subtreeMemberMin(node), unboundThreadMin());
}

InterChiplet::InnerTimeType HierSyncTree::globalFrontier() const {
    InterChiplet::InnerTimeType frontier = HST_INF;
    for (std::size_t i = 0; i < m_thread_time.size(); ++i) {
        if (!m_thread_alive[i] || m_thread_frozen[i]) continue;
        frontier = std::min(frontier, m_thread_time[i]);
    }
    return frontier;
}

InterChiplet::InnerTimeType HierSyncTree::frontierFor(
    const InterChiplet::AddrType &src, const InterChiplet::AddrType &dst) const {
    if (m_root < 0) return globalFrontier();
    int src_leaf = leafFor(addrKey(src));
    int dst_leaf = leafFor(addrKey(dst));
    // Members outside the profiled tree are resolved at the root GM.
    if (src_leaf < 0 || dst_leaf < 0)
        return std::min(globalFrontier(), nodeFrontier(m_root));
    return nodeFrontier(lca(src_leaf, dst_leaf));
}

bool HierSyncTree::canCommit(const InterChiplet::AddrType &src,
                             const InterChiplet::AddrType &dst,
                             InterChiplet::InnerTimeType time) const {
    if (!active()) return true;
    return time <= frontierFor(src, dst) + HST_EPS;
}

void HierSyncTree::noteCommit(const InterChiplet::AddrType &src,
                              const InterChiplet::AddrType &dst,
                              InterChiplet::InnerTimeType time) {
    if (!active()) return;
    ++m_committed_events;
    int level = 0;
    int src_leaf = leafFor(addrKey(src));
    int dst_leaf = leafFor(addrKey(dst));
    if (src_leaf >= 0 && dst_leaf >= 0) {
        int ancestor = lca(src_leaf, dst_leaf);
        level = m_nodes[ancestor].level;
    }
    ++m_commit_level_count[level];
    // The hierarchy pays off whenever an event commits before the global
    // (root) frontier has reached it.
    if (time > globalFrontier() + HST_EPS) ++m_early_commits;
}

void HierSyncTree::resetTree() {
    m_nodes.clear();
    m_leaf.clear();
    m_root = -1;
}

void HierSyncTree::finish() {
    if (!m_enabled) return;
    if (m_root < 0 && m_members.size() >= 2) rebuild("finish");
    m_runtime.stop();
    dump();
}

void HierSyncTree::dump() const {
    std::ofstream out(m_output_file.c_str());
    if (!out) return;
    out << std::fixed << std::setprecision(6);
    out << "peak_active_gm_event_workers " << m_runtime.peakEventWorkers() << "\n";
    out << "enabled " << (m_enabled ? 1 : 0) << "\n";
    out << "profile_window_cycles " << m_profile_window << "\n";
    out << "phase_cycles " << m_phase_cycles << "\n";
    out << "fanout " << m_fanout << "\n";
    out << "simlets " << m_members.size() << "\n";
    out << "gm_nodes " << m_nodes.size() << "\n";
    out << "static_leaf " << m_static_leaf << "\n";
    out << "tree_rebuilds " << m_build_count << "\n";
    out << "skipped_rebuilds " << m_skipped_rebuilds << "\n";
    out << "events " << m_event_count << "\n";
    out << "local_leaf_events " << m_local_leaf_events << "\n";
    out << "cross_domain_events " << m_cross_domain_events << "\n";
    // Subset of cross_domain_events whose LCA is the root GM (NOT a
    // separate category; do not add to the sum below).
    out << "root_resolved_events " << m_root_resolved_events << "\n";
    out << "unclassified_events " << m_unclassified_events << "\n";
    // Identity check: events == local_leaf + cross_domain + unclassified.
    // Profile-window events are intentionally included in unclassified.
    out << "events_sum_check "
        << (m_local_leaf_events + m_cross_domain_events + m_unclassified_events)
        << "\n";
    out << "avg_cross_lca_depth "
        << (m_cross_domain_events == 0
                ? 0.0
                : static_cast<double>(m_total_lca_depth) / m_cross_domain_events)
        << "\n";
    out << "avg_tree_height "
        << (m_build_count == 0
                ? 0.0
                : static_cast<double>(m_total_tree_height) / m_build_count)
        << "\n";
    out << "estimated_gm_overhead " << m_estimated_gm_overhead << "\n";
    out << "profiling_overhead_ms " << m_profile_ms << "\n";
    out << "tree_build_overhead_ms " << m_build_ms << "\n";
    out << "locality_threshold " << m_locality_threshold << "\n";
    out << "last_cut_ratio " << m_last_cut_ratio << "\n";
    out << "last_profile_coverage " << (m_build_records.empty() ? 0 : m_build_records.back().coverage) << "\n";
    out << "flat_tree " << (m_flat_tree ? 1 : 0) << "\n";
    out << "flat_builds " << m_flat_builds << "\n";
    out << "committed_events " << m_committed_events << "\n";
    out << "early_commits " << m_early_commits << "\n";
    out << "late_clamped_records " << m_late_clamped << "\n";
    for (std::map<int, long>::const_iterator it = m_commit_level_count.begin();
         it != m_commit_level_count.end(); ++it) {
        out << "commits_resolved_at_level_" << it->first << " " << it->second
            << "\n";
    }

    // Experiment 1: intra-domain (leaf GM) vs cross-domain (above leaf)
    // synchronization events. Fallback commits are classified by their LCA.
    long classified = m_commit_intra + m_commit_cross;
    out << "intra_domain_commits " << m_commit_intra << "\n";
    out << "cross_domain_commits " << m_commit_cross << "\n";
    out << "fallback_commits " << m_fallback_commits << "\n";
    out << "intra_domain_ratio "
        << (classified == 0 ? 0.0
                            : static_cast<double>(m_commit_intra) / classified)
        << "\n";
    out << "cross_domain_ratio "
        << (classified == 0 ? 0.0
                            : static_cast<double>(m_commit_cross) / classified)
        << "\n";

    // Experiment 1: per-episode profiling and tree (re)build overhead.
    out << "\n[builds]\n";
    for (std::size_t i = 0; i < m_build_records.size(); ++i) {
        const BuildRecord &r = m_build_records[i];
        out << "build " << r.index << " reason " << r.reason
            << " phase " << r.phase << " profile_start_cycle "
            << logLong(r.profile_start_cycle) << " profile_end_cycle "
            << logLong(r.profile_end_cycle) << " profiled_events "
            << r.profiled_events << " profile_ms " << r.profile_ms
            << " build_ms " << r.build_ms << " cut_ratio "
            << r.cut_ratio << " coverage " << r.coverage << " flat " << (r.flat ? 1 : 0) << " gms "
            << r.gm_count << " height " << r.height << "\n";
    }

    out << "\n[profile_skips]\n";
    for (std::size_t i = 0; i < m_skip_records.size(); ++i) {
        const SkipRecord &r = m_skip_records[i];
        out << "skip " << r.index << " phase " << r.phase << " reason "
            << r.reason << " profile_start_cycle "
            << logLong(r.profile_start_cycle) << " profile_end_cycle "
            << logLong(r.profile_end_cycle)
            << " profiled_events " << r.profiled_events
            << " profile_ms " << r.profile_ms << " build_ms "
            << r.build_ms << " action " << r.action << "\n";
    }

    out << "\n[profile_graphs]\n";
    for (std::size_t i = 0; i < m_build_records.size(); ++i) {
        const BuildRecord &r = m_build_records[i];
        if (r.profile_graph.empty()) continue;
        out << "profile build " << r.index << " phase " << r.phase
            << " graph_edges " << r.profile_graph.size() << "\n";
        for (std::size_t e = 0; e < r.profile_graph.size(); ++e) {
            out << "edge " << r.profile_graph[e].first.first << " "
                << r.profile_graph[e].first.second << " weight "
                << r.profile_graph[e].second << "\n";
        }
        out << "partition_nodes " << r.partition_nodes.size() << "\n";
        for (std::size_t n = 0; n < r.partition_nodes.size(); ++n) {
            const Node &node = r.partition_nodes[n];
            out << "gm " << node.id << " parent " << node.parent
                << " level " << node.level << " members";
            for (std::size_t m = 0; m < node.members.size(); ++m)
                out << " " << node.members[m];
            out << " children";
            for (std::size_t c = 0; c < node.children.size(); ++c)
                out << " " << node.children[c];
            out << "\n";
        }
    }
    for (std::size_t i = 0; i < m_skip_records.size(); ++i) {
        const SkipRecord &r = m_skip_records[i];
        if (r.profile_graph.empty()) continue;
        out << "profile skip " << r.index << " phase " << r.phase
            << " action " << r.action << " graph_edges "
            << r.profile_graph.size() << "\n";
        for (std::size_t e = 0; e < r.profile_graph.size(); ++e) {
            out << "edge " << r.profile_graph[e].first.first << " "
                << r.profile_graph[e].first.second << " weight "
                << r.profile_graph[e].second << "\n";
        }
        out << "partition_nodes " << r.partition_nodes.size() << "\n";
        for (std::size_t n = 0; n < r.partition_nodes.size(); ++n) {
            const Node &node = r.partition_nodes[n];
            out << "gm " << node.id << " parent " << node.parent
                << " level " << node.level << " members";
            for (std::size_t m = 0; m < node.members.size(); ++m)
                out << " " << node.members[m];
            out << " children";
            for (std::size_t c = 0; c < node.children.size(); ++c)
                out << " " << node.children[c];
            out << "\n";
        }
    }

    // Experiment 1: per-GM utilization for every tree incarnation
    // (busy time handling messages / GM thread lifetime).
    out << "\n[gm_utilization]\n";
    // Utilization = (event-busy + profile-busy) / lifetime.
    //  - event_busy_ms: union of the in-flight intervals of all events this
    //    GM touched (busy from the moment the GM starts handling an event
    //    until the event is resolved, including while it is escalated to
    //    ancestor GMs).
    //  - profile_busy_ms: profiling/partitioning time for this tree,
    //    attributed to the root GM (the coordinator) so GM busy caused by
    //    events seen during profiling is included (Issue 3); 0 for non-root.
    //  - proc_ms: raw message-processing CPU time, kept for reference.
    const std::vector<GmStat> &stats = m_runtime.gmStats();
    double util_sum = 0.0;
    long util_cnt = 0;
    for (std::size_t i = 0; i < stats.size(); ++i) {
        const GmStat &s = stats[i];
        double busy = s.event_busy_ms + s.profile_busy_ms;
        double util = s.lifetime_ms > 0.0 ? busy / s.lifetime_ms : 0.0;
        util_sum += util;
        ++util_cnt;
        out << "tree " << s.generation << " gm " << s.gm_id << " parent "
            << s.parent << " level " << s.level << " leaf " << (s.is_leaf ? 1 : 0)
            << " members " << s.member_count << " event_busy_ms "
            << s.event_busy_ms << " profile_busy_ms "
            << s.profile_busy_ms << " lifetime_ms "
            << s.lifetime_ms << " utilization " << util
            << " proc_ms " << s.busy_ms << " messages " << s.messages
            << " events " << s.events_registered << " commits " << s.commits
            << "\n";
    }
    out << "avg_gm_utilization "
        << (util_cnt > 0 ? util_sum / util_cnt : 0.0) << "\n";
    out << "\n[threads]\n";
    for (std::size_t i = 0; i < m_thread_member.size(); ++i) {
        out << "thread " << i << " member "
            << (m_thread_member[i].empty() ? "-" : m_thread_member[i])
            << " time " << logLong(m_thread_time[i]) << " alive "
            << static_cast<int>(m_thread_alive[i]) << " frozen "
            << static_cast<int>(m_thread_frozen[i]) << "\n";
    }
    out << "\n[nodes]\n";
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        out << "gm " << m_nodes[i].id << " parent " << m_nodes[i].parent
            << " level " << m_nodes[i].level << " members";
        for (std::size_t j = 0; j < m_nodes[i].members.size(); ++j)
            out << " " << m_nodes[i].members[j];
        out << "\n";
    }
}

void HierSyncTree::publishPartition() const {
    if (m_partition_file.empty()) return;
    const std::string tmp = m_partition_file + ".tmp";
    std::ofstream out(tmp.c_str(), std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot write NoI partition " + tmp);
    out << "version " << m_build_count << "\n";
    for (const auto &member : m_leaf) {
        long x, y;
        if (sscanf(member.first.c_str(), "%ld,%ld", &x, &y) == 2)
            out << x << " " << y << " " << member.second << "\n";
    }
    out.close();
    if (!out || std::rename(tmp.c_str(), m_partition_file.c_str()) != 0)
        throw std::runtime_error("Cannot publish NoI partition " + m_partition_file);
}
