#pragma once

#include <pthread.h>
#include <time.h>

#include <functional>
#include <deque>
#include <atomic>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "global_define.h"
#include "net_bench.h"

/**
 * @defgroup gm_runtime
 * @brief Threaded GM hierarchy: one thread + one mutex per GM, pipes between
 * GMs (paper Section 5, single-machine realization).
 *
 * Every GM of the synchronization tree runs as its own pthread with a pipe
 * as mailbox and a private mutex protecting its published state. Bridge
 * threads post simlet progress/events to the leaf GM owning the issuing
 * chiplet; cross-domain events are escalated GM-to-GM through pipes until
 * they reach the lowest common ancestor, which alone decides their commit.
 * Events of two different domains are therefore handled concurrently by two
 * different GM threads without sharing any lock.
 *
 * Committed events flow through a pipe to a single sink thread which hands
 * them (under the global simulator mutex, briefly) to the NoI commit path.
 * @{
 */

/**
 * @brief Fixed-size message exchanged through GM pipes. sizeof(GmMessage)
 * is far below PIPE_BUF, so concurrent writers never interleave a message.
 */
struct GmMessage {
    enum Type {
        MSG_PROGRESS = 1,  ///< simlet target-time / freeze update -> leaf GM
        MSG_EVENT = 2,     ///< communication event (bench record) -> LCA GM
        MSG_FRONTIER = 3,  ///< child GM frontier report -> parent GM
        MSG_COMMIT = 4,    ///< committed event -> sink thread
        MSG_SHUTDOWN = 5,  ///< terminate a GM/sink thread
    };

    int type;
    int sender;        ///< GM id of the sending GM, -1 for bridge threads.
    int thread;        ///< PROGRESS: simlet thread id.
    int frozen;        ///< PROGRESS: freeze flag.
    int commit_level;  ///< COMMIT: tree level of the resolving GM.
    int commit_leaf;   ///< COMMIT: resolving GM is a leaf (intra-domain).
    int commit_gm;     ///< COMMIT: id of the resolving GM (its NoI domain).
    int pac_size;      ///< EVENT/COMMIT payload.
    long event_id;     ///< EVENT: identity for busy-interval tracking.
    long desc;
    long src_x, src_y;  ///< EVENT/COMMIT endpoints; PROGRESS member address.
    long dst_x, dst_y;
    double time;      ///< PROGRESS time / EVENT src cycle / FRONTIER value.
    double dst_time;  ///< EVENT/COMMIT destination cycle.
};

/**
 * @brief One committed event delivered to the sink callback.
 */
struct GmCommittedEvent {
    NetworkBenchItem item;
    int level;
    bool leaf;   ///< resolved at a leaf GM (intra-domain event).
    int gm_id;   ///< id of the resolving GM (its NoI domain).
};

/**
 * @brief Usage statistics of one GM thread within one tree incarnation
 * (generation).
 *
 * Utilization = event-busy time / thread lifetime, where event-busy is the
 * UNION of the in-flight intervals of all communication events this GM has
 * touched: an interval opens when the GM starts handling the event and
 * closes only when the event is finally resolved (committed) - even while
 * the event has been escalated to an ancestor GM, this GM stays busy.
 */
struct GmStat {
    int generation;  ///< tree incarnation index (1 = first build).
    int gm_id;
    int parent;
    int level;
    bool is_leaf;
    int member_count;
    double busy_ms;        ///< CPU time spent processing messages.
    double event_busy_ms;  ///< union of event in-flight intervals (busy state).
    double profile_busy_ms;  ///< profiling/partitioning busy (root GM only).
    double lifetime_ms;    ///< thread lifetime.
    long messages;         ///< messages handled.
    long events_registered;  ///< events resolved at this GM (it is the LCA).
    long commits;            ///< events this GM committed to the sink.
};

class GmRuntime {
  public:
    /**
     * @brief Topology snapshot handed over by the tree builder. Members are
     * only meaningful for leaves; coverage is derived internally.
     */
    struct TopoNode {
        int id;
        int parent;
        int level;
        std::vector<int> children;
        std::vector<std::string> members;
    };

    /**
     * @brief Callback invoked from the sink thread with a batch of committed
     * events. The callback is responsible for taking the global simulator
     * mutex (the runtime itself never holds it).
     */
    typedef std::function<void(std::vector<GmCommittedEvent> &)> CommitSink;

    GmRuntime();
    ~GmRuntime();

    void setCommitSink(CommitSink sink);
    bool started() const { return m_started; }
    unsigned peakEventWorkers() const { return m_peak_processing.load(); }

    /**
     * @brief Spawn (or respawn after a tree rebuild) one thread per GM.
     * Pending events of a previous incarnation are migrated into the new
     * tree. Seeds initialize the leaf member clocks.
     */
    void start(const std::vector<TopoNode> &nodes, int root,
               const std::map<std::string, double> &member_time_seed,
               const std::map<std::string, char> &member_frozen_seed,
               double coordinator_profile_ms = 0.0);

    /**
     * @brief Drain and join every GM thread and the sink thread.
     */
    void stop();

    /**
     * @brief Post bridge-side messages (taken outside the global mutex).
     * PROGRESS is routed to the leaf GM owning the member; EVENT to the
     * leaf GM of its source (escalated to the LCA by the GMs themselves).
     */
    void post(const std::vector<GmMessage> &msgs);

    /**
     * @brief Pre-register an event timestamp in the in-flight set while the
     * caller still holds the global simulator mutex (i.e. before the outbox
     * flush that post()s the event). heldMin() must see the event from the
     * moment it exists, otherwise a concurrent NoI step can advance past
     * its timestamp and force a late clamp (timing error).
     */
    void reserveEvent(double time) { inflightAdd(time); }

    /**
     * @brief Smallest timestamp among uncommitted events (pending at some
     * GM or still in flight inside a pipe); -1 when none. Used to cap the
     * NoI advance bound so causality is preserved.
     */
    double heldMin();
    // Called by the sink while holding the simulator lock, after bench insertion.
    void acknowledgeDelivered(const std::vector<GmCommittedEvent> &events);

    /**
     * @brief Withdraw every pending event (all-freeze / exit fallback);
     * they are appended to __out for an unconditional centralized commit.
     */
    void stealPending(std::vector<NetworkBenchItem> &out);

    /**
     * @brief Minimum target time over live unfrozen threads not yet bound
     * to a chiplet; conservatively bounds every GM frontier.
     */
    double unboundMin();

    /**
     * @brief Diagnostic snapshot of uncommitted-event accounting (pending
     * counts per GM and the in-flight multiset head).
     */
    std::string debugHeldState();

    /**
     * @brief Per-GM usage statistics of all tree incarnations so far
     * (collected when a GM thread set is torn down or at stop()).
     */
    const std::vector<GmStat> &gmStats() const { return m_stats; }

  private:
    /**
     * @brief A communication event held by a GM, carrying the identity
     * used for busy-interval tracking.
     */
    struct PendingEvent {
        NetworkBenchItem item;
        long id;
    };

    struct Gm {
        int id;
        int parent;
        int level;
        bool is_leaf;
        std::vector<int> children;
        std::set<std::string> members;   ///< leaf members.
        std::set<std::string> coverage;  ///< subtree members.
        int pipe_rd;
        int pipe_wr;
        pthread_t tid;

        /**
         * @brief Per-GM lock: protects the published frontier, the pending
         * event list and the busy-interval accounting (which is updated by
         * other GM threads when they resolve an escalated event). Never
         * held while writing to a pipe.
         */
        pthread_mutex_t mtx;
        double frontier;
        std::vector<PendingEvent> pending;

        // Busy-interval accounting (mtx): union of in-flight intervals of
        // the events this GM has touched.
        std::set<long> open_events;
        int active_events;
        double busy_interval_start_ns;
        double event_busy_ns;
        double profile_busy_ns;  ///< profiling/partitioning busy (root only).

        // Thread-confined state (only touched by the GM's own thread).
        std::map<std::string, double> member_time;
        std::map<std::string, char> member_frozen;
        std::map<int, double> child_frontier;

        // Usage accounting (thread-confined; read after pthread_join).
        struct timespec t_start;
        struct timespec t_end;
        double busy_ns;
        long messages;
        long events_registered;
        long commits;

        GmRuntime *rt;
    };

    static void *gmThreadEntry(void *arg);
    static void *sinkThreadEntry(void *arg);
    void gmThreadMain(Gm *gm);
    void sinkThreadMain();

    static std::string keyOf(long x, long y);
    static bool readMessage(int fd, GmMessage &msg);
    static void writeMessage(int fd, const GmMessage &msg);
    /**
     * @brief Drain EVENT messages left in a mailbox pipe after its GM
     * thread was joined (e.g. escalations forwarded after the parent had
     * already processed its SHUTDOWN).
     */
    static void drainResidualEvents(int fd, std::vector<NetworkBenchItem> &out);

    double computeFrontierLocked(Gm *gm) const;
    /** Recompute frontier, release eligible events, report upward. */
    void refreshGm(Gm *gm);
    void registerEvent(Gm *gm, const GmMessage &msg);
    void emitCommits(Gm *gm, std::vector<PendingEvent> &commits);
    void sendFrontierUp(Gm *gm, double frontier);

    static double nowNs();
    /** Open the busy interval of event __id at __gm (idempotent). */
    void openEvent(Gm *gm, long id);
    /** Close the busy interval of event __id at __gm (idempotent). */
    void closeEventAt(Gm *gm, long id, double now_ns);
    /**
     * @brief Close the busy interval of a resolved event at every GM on
     * its escalation path: from the leaf GM it entered at up to (and
     * including) the resolving GM.
     */
    void closeEventPath(const NetworkBenchItem &item, int resolver_id, long id);

    void inflightAdd(double time);
    void inflightRemove(double time);

    void startLocked(const std::vector<TopoNode> &nodes, int root,
                     const std::map<std::string, double> &time_seed,
                     const std::map<std::string, char> &frozen_seed,
                     double coordinator_profile_ms);
    void stopGmThreadsLocked();
    void collectStatsLocked();

  private:
    /**
     * @brief Guards the topology tables used by posters: posts take the
     * read side (concurrent, non-blocking among each other), start()/stop()
     * take the write side while swapping the GM thread set.
     */
    pthread_rwlock_t m_topo_lock;

    /**
     * @brief Runtime-level lock for the unbound-thread table and the
     * in-flight event multiset.
     */
    pthread_mutex_t m_rt_mtx;

    std::vector<Gm *> m_gms;
    std::map<std::string, int> m_leaf_of;
    int m_root;
    bool m_started;

    pthread_mutex_t m_sink_mtx;
    pthread_cond_t m_sink_cv;
    std::deque<GmMessage> m_sink_queue;
    void queueSink(const GmMessage &message);
    pthread_t m_sink_tid;
    bool m_sink_started;
    CommitSink m_sink_cb;

    // Threads not yet bound to a chiplet address (m_rt_mtx).
    std::map<int, std::pair<double, char> > m_unbound;

    // Monotonic event id source for busy-interval tracking (m_rt_mtx).
    long m_next_event_id;
    // Timestamps of events posted but not yet pending/committed (m_rt_mtx).
    std::multiset<double> m_inflight;

    // Per-generation GM usage statistics.
    std::atomic<unsigned> m_processing{0}, m_peak_processing{0};
    int m_generation;
    std::vector<GmStat> m_stats;
};
/**
 * @}
 */
