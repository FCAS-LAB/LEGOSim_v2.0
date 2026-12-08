#include "gm_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "spdlog/spdlog.h"

static const double GMRT_INF = std::numeric_limits<double>::max();
static const double GMRT_EPS = 1e-9;

static long logLong(double value) { return static_cast<long>(value); }

GmRuntime::GmRuntime()
    : m_root(-1), m_started(false),
      m_sink_started(false), m_generation(0), m_next_event_id(1) {
    pthread_rwlock_init(&m_topo_lock, NULL);
    pthread_mutex_init(&m_rt_mtx, NULL);
    pthread_mutex_init(&m_sink_mtx, NULL);
    pthread_cond_init(&m_sink_cv, NULL);
}

double GmRuntime::nowNs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

// ---------------------------------------------------------------------------
// Busy-interval accounting: a GM is busy from the moment it starts handling
// a communication event until the event is finally resolved, even while the
// event is escalated to an ancestor GM. Overlapping events are merged
// (union of intervals), so utilization never exceeds 1.
// ---------------------------------------------------------------------------

void GmRuntime::openEvent(Gm *gm, long id) {
    if (id <= 0) return;
    double now = nowNs();
    pthread_mutex_lock(&gm->mtx);
    if (gm->open_events.insert(id).second) {
        if (gm->active_events == 0) gm->busy_interval_start_ns = now;
        ++gm->active_events;
    }
    pthread_mutex_unlock(&gm->mtx);
}

void GmRuntime::closeEventAt(Gm *gm, long id, double now_ns) {
    if (id <= 0) return;
    pthread_mutex_lock(&gm->mtx);
    if (gm->open_events.erase(id)) {
        --gm->active_events;
        if (gm->active_events == 0)
            gm->event_busy_ns += now_ns - gm->busy_interval_start_ns;
    }
    pthread_mutex_unlock(&gm->mtx);
}

void GmRuntime::closeEventPath(const NetworkBenchItem &item, int resolver_id,
                               long id) {
    if (id <= 0 || resolver_id < 0) return;
    double now = nowNs();
    // The event entered at the leaf GM of its source and was escalated
    // along parent pointers up to the resolver.
    std::map<std::string, int>::const_iterator it =
        m_leaf_of.find(keyOf(DIM_X(item.m_src), DIM_Y(item.m_src)));
    int g = it == m_leaf_of.end() ? m_root : it->second;
    while (g >= 0) {
        closeEventAt(m_gms[g], id, now);
        if (g == resolver_id) break;
        g = m_gms[g]->parent;
    }
}

GmRuntime::~GmRuntime() {
    stop();
    pthread_rwlock_destroy(&m_topo_lock);
    pthread_mutex_destroy(&m_rt_mtx);
    pthread_cond_destroy(&m_sink_cv);
    pthread_mutex_destroy(&m_sink_mtx);
}

void GmRuntime::setCommitSink(CommitSink sink) { m_sink_cb = sink; }

std::string GmRuntime::keyOf(long x, long y) {
    return std::to_string(x) + "," + std::to_string(y);
}

bool GmRuntime::readMessage(int fd, GmMessage &msg) {
    char *buf = reinterpret_cast<char *>(&msg);
    std::size_t got = 0;
    while (got < sizeof(GmMessage)) {
        ssize_t n = read(fd, buf + got, sizeof(GmMessage) - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += n;
    }
    return true;
}

void GmRuntime::writeMessage(int fd, const GmMessage &msg) {
    const char *buf = reinterpret_cast<const char *>(&msg);
    std::size_t put = 0;
    while (put < sizeof(GmMessage)) {
        ssize_t n = write(fd, buf + put, sizeof(GmMessage) - put);
        if (n < 0) {
            if (errno == EINTR) continue;
            spdlog::error("[gm-runtime] pipe write failed: {}", strerror(errno));
            return;
        }
        put += n;
    }
}

void GmRuntime::inflightAdd(double time) {
    pthread_mutex_lock(&m_rt_mtx);
    m_inflight.insert(time);
    pthread_mutex_unlock(&m_rt_mtx);
}

void GmRuntime::inflightRemove(double time) {
    pthread_mutex_lock(&m_rt_mtx);
    std::multiset<double>::iterator it = m_inflight.find(time);
    if (it != m_inflight.end()) m_inflight.erase(it);
    pthread_mutex_unlock(&m_rt_mtx);
}

double GmRuntime::unboundMin() {
    pthread_mutex_lock(&m_rt_mtx);
    double frontier = GMRT_INF;
    for (std::map<int, std::pair<double, char> >::const_iterator it =
             m_unbound.begin();
         it != m_unbound.end(); ++it) {
        if (it->second.second) continue;  // frozen
        frontier = std::min(frontier, it->second.first);
    }
    pthread_mutex_unlock(&m_rt_mtx);
    return frontier;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void GmRuntime::start(const std::vector<TopoNode> &nodes, int root,
                      const std::map<std::string, double> &time_seed,
                      const std::map<std::string, char> &frozen_seed,
                      double coordinator_profile_ms) {
    if (!m_sink_cb || nodes.empty() || root < 0) return;
    pthread_rwlock_wrlock(&m_topo_lock);
    startLocked(nodes, root, time_seed, frozen_seed, coordinator_profile_ms);
    pthread_rwlock_unlock(&m_topo_lock);
}

void GmRuntime::startLocked(const std::vector<TopoNode> &nodes, int root,
                            const std::map<std::string, double> &time_seed,
                            const std::map<std::string, char> &frozen_seed,
                            double coordinator_profile_ms) {
    // Migrate events of the previous tree incarnation: both the pending
    // lists and the mailbox residue. Residue exists because a child GM may
    // escalate an event to its parent's pipe after the parent has already
    // processed its SHUTDOWN; once every GM thread has been joined the
    // pipes are stable and can be drained safely.
    std::vector<NetworkBenchItem> migrated;
    std::vector<NetworkBenchItem> residue;
    if (m_started) {
        stopGmThreadsLocked();
        collectStatsLocked();
        for (std::size_t i = 0; i < m_gms.size(); ++i) {
            Gm *gm = m_gms[i];
            for (std::size_t j = 0; j < gm->pending.size(); ++j)
                migrated.push_back(gm->pending[j].item);
            drainResidualEvents(gm->pipe_rd, residue);
            pthread_mutex_destroy(&gm->mtx);
            close(gm->pipe_rd);
            close(gm->pipe_wr);
            delete gm;
        }
        m_gms.clear();
        m_leaf_of.clear();
    }

    if (!m_sink_started) {
        if (pthread_create(&m_sink_tid, NULL, sinkThreadEntry, this) != 0) {
            perror("pthread_create");
            return;
        }
        m_sink_started = true;
    }

    // Instantiate one Gm per tree node.
    m_root = root;
    m_gms.resize(nodes.size(), NULL);
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        Gm *gm = new Gm();
        gm->id = nodes[i].id;
        gm->parent = nodes[i].parent;
        gm->level = nodes[i].level;
        gm->children = nodes[i].children;
        gm->is_leaf = nodes[i].children.empty();
        gm->rt = this;
        gm->frontier = 0.0;
        gm->busy_ns = 0.0;
        gm->active_events = 0;
        gm->busy_interval_start_ns = 0.0;
        gm->event_busy_ns = 0.0;
        gm->profile_busy_ns = 0.0;
        gm->messages = 0;
        gm->events_registered = 0;
        gm->commits = 0;
        memset(&gm->t_start, 0, sizeof(gm->t_start));
        memset(&gm->t_end, 0, sizeof(gm->t_end));
        if (gm->is_leaf) {
            for (std::size_t j = 0; j < nodes[i].members.size(); ++j) {
                const std::string &m = nodes[i].members[j];
                gm->members.insert(m);
                m_leaf_of[m] = gm->id;
                std::map<std::string, double>::const_iterator ts =
                    time_seed.find(m);
                gm->member_time[m] = ts == time_seed.end() ? 0.0 : ts->second;
                std::map<std::string, char>::const_iterator fs =
                    frozen_seed.find(m);
                gm->member_frozen[m] = fs == frozen_seed.end() ? 0 : fs->second;
            }
        } else {
            for (std::size_t j = 0; j < gm->children.size(); ++j)
                gm->child_frontier[gm->children[j]] = 0.0;
        }
        int fds[2];
        if (pipe(fds) < 0) {
            perror("pipe");
            delete gm;
            return;
        }
        gm->pipe_rd = fds[0];
        gm->pipe_wr = fds[1];
        pthread_mutex_init(&gm->mtx, NULL);
        m_gms[gm->id] = gm;
    }

    // Coverage = union of subtree leaf members (bottom-up over levels).
    std::vector<int> order;
    for (std::size_t i = 0; i < m_gms.size(); ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [this](int a, int b) {
        return m_gms[a]->level > m_gms[b]->level;
    });
    for (std::size_t i = 0; i < order.size(); ++i) {
        Gm *gm = m_gms[order[i]];
        if (gm->is_leaf) {
            gm->coverage = gm->members;
        } else {
            for (std::size_t j = 0; j < gm->children.size(); ++j) {
                Gm *child = m_gms[gm->children[j]];
                gm->coverage.insert(child->coverage.begin(),
                                    child->coverage.end());
            }
        }
    }

    // Issue 3: profiling/partitioning is a centralized coordinator activity
    // in this single-machine realization (one global communication graph,
    // not per-domain). Attribute its cost to the root GM, which is the
    // global coordinator, so the GM-busy of events handled during profiling
    // is reflected in utilization rather than dropped.
    if (root >= 0 && root < static_cast<int>(m_gms.size()))
        m_gms[root]->profile_busy_ns = coordinator_profile_ms * 1e6;

    for (std::size_t i = 0; i < m_gms.size(); ++i) {
        if (pthread_create(&m_gms[i]->tid, NULL, gmThreadEntry, m_gms[i]) != 0) {
            perror("pthread_create");
            return;
        }
    }
    m_started = true;
    ++m_generation;
    spdlog::info("[gm-runtime] started {} GM threads (root GM {}, generation {}).",
                 m_gms.size(), m_root, m_generation);

    // Re-inject migrated events. Pending-sourced events left the in-flight
    // set at registration and must re-enter it; pipe-residue events never
    // left it, so injecting them again must not double-count.
    auto reinject = [this](const std::vector<NetworkBenchItem> &items,
                           bool add_inflight) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const NetworkBenchItem &item = items[i];
            GmMessage msg;
            memset(&msg, 0, sizeof(msg));
            msg.type = GmMessage::MSG_EVENT;
            msg.sender = -1;
            msg.src_x = DIM_X(item.m_src);
            msg.src_y = DIM_Y(item.m_src);
            msg.dst_x = DIM_X(item.m_dst);
            msg.dst_y = DIM_Y(item.m_dst);
            msg.time = item.m_src_cycle;
            msg.dst_time = item.m_dst_cycle;
            msg.pac_size = item.m_pac_size;
            msg.desc = item.m_desc;
            pthread_mutex_lock(&m_rt_mtx);
            msg.event_id = m_next_event_id++;
            pthread_mutex_unlock(&m_rt_mtx);
            std::map<std::string, int>::const_iterator it =
                m_leaf_of.find(keyOf(msg.src_x, msg.src_y));
            int target = it == m_leaf_of.end() ? m_root : it->second;
            // Reservation persists across pending, migration and commit delivery.
            (void)add_inflight;
            writeMessage(m_gms[target]->pipe_wr, msg);
        }
    };
    reinject(migrated, true);
    reinject(residue, false);
}

void GmRuntime::drainResidualEvents(int fd, std::vector<NetworkBenchItem> &out) {
    GmMessage msg;
    while (true) {
        pollfd pfd = {fd, POLLIN, 0};
        if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLIN)) break;
        if (!readMessage(fd, msg)) break;
        if (msg.type != GmMessage::MSG_EVENT) continue;
        NetworkBenchItem item;
        item.m_src_cycle = msg.time;
        item.m_dst_cycle = msg.dst_time;
        item.m_id = 1;
        item.m_src.push_back(msg.src_x);
        item.m_src.push_back(msg.src_y);
        item.m_dst.push_back(msg.dst_x);
        item.m_dst.push_back(msg.dst_y);
        item.m_pac_size = msg.pac_size;
        item.m_desc = msg.desc;
        out.push_back(item);
    }
}

void GmRuntime::stopGmThreadsLocked() {
    GmMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = GmMessage::MSG_SHUTDOWN;
    // Join descendants before stopping ancestors: no child can write to an
    // already stopped parent, so shutdown needs no residual-message race.
    std::vector<Gm *> order = m_gms;
    std::sort(order.begin(), order.end(), [](Gm *a, Gm *b) { return a->level > b->level; });
    for (Gm *gm : order) {
        writeMessage(gm->pipe_wr, msg);
        pthread_join(gm->tid, NULL);
    }
    m_started = false;
}

void GmRuntime::collectStatsLocked() {
    for (std::size_t i = 0; i < m_gms.size(); ++i) {
        Gm *gm = m_gms[i];
        GmStat stat;
        stat.generation = m_generation;
        stat.gm_id = gm->id;
        stat.parent = gm->parent;
        stat.level = gm->level;
        stat.is_leaf = gm->is_leaf;
        stat.member_count = static_cast<int>(gm->is_leaf ? gm->members.size()
                                                         : gm->coverage.size());
        stat.busy_ms = gm->busy_ns / 1e6;
        stat.event_busy_ms = gm->event_busy_ns / 1e6;
        stat.profile_busy_ms = gm->profile_busy_ns / 1e6;
        double life_ns =
            (gm->t_end.tv_sec - gm->t_start.tv_sec) * 1e9 +
            (gm->t_end.tv_nsec - gm->t_start.tv_nsec);
        stat.lifetime_ms = life_ns > 0 ? life_ns / 1e6 : 0.0;
        stat.messages = gm->messages;
        stat.events_registered = gm->events_registered;
        stat.commits = gm->commits;
        m_stats.push_back(stat);
    }
}

void GmRuntime::stop() {
    std::vector<GmCommittedEvent> leftovers;
    pthread_rwlock_wrlock(&m_topo_lock);
    if (m_started) {
        stopGmThreadsLocked();
        collectStatsLocked();
        // Commit whatever is still pending (or stuck in a mailbox pipe) so
        // nothing is lost at shutdown.
        for (std::size_t i = 0; i < m_gms.size(); ++i) {
            Gm *gm = m_gms[i];
            std::vector<NetworkBenchItem> items;
            for (std::size_t j = 0; j < gm->pending.size(); ++j)
                items.push_back(gm->pending[j].item);
            drainResidualEvents(gm->pipe_rd, items);
            for (std::size_t j = 0; j < items.size(); ++j) {
                GmCommittedEvent ev;
                ev.item = items[j];
                ev.level = gm->level;
                ev.leaf = gm->is_leaf;
                ev.gm_id = gm->id;
                leftovers.push_back(ev);
            }
            pthread_mutex_destroy(&gm->mtx);
            close(gm->pipe_rd);
            close(gm->pipe_wr);
            delete gm;
        }
        m_gms.clear();
        m_leaf_of.clear();
        pthread_mutex_lock(&m_rt_mtx);
        m_inflight.clear();
        pthread_mutex_unlock(&m_rt_mtx);

    }
    pthread_rwlock_unlock(&m_topo_lock);
    if (!leftovers.empty() && m_sink_cb) m_sink_cb(leftovers);
    if (m_sink_started) {
        GmMessage msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = GmMessage::MSG_SHUTDOWN;
        queueSink(msg);
        pthread_join(m_sink_tid, NULL);
        m_sink_started = false;
    }
}

// ---------------------------------------------------------------------------
// Bridge-side posting (no global mutex required; read lock only)
// ---------------------------------------------------------------------------

void GmRuntime::post(const std::vector<GmMessage> &msgs) {
    pthread_rwlock_rdlock(&m_topo_lock);
    if (!m_started) {
        pthread_rwlock_unlock(&m_topo_lock);
        // Events were reserved (inflightAdd) at creation time under the
        // global mutex; drop the reservations of messages we cannot
        // deliver so heldMin() does not block the NoI forever.
        for (std::size_t i = 0; i < msgs.size(); ++i)
            if (msgs[i].type == GmMessage::MSG_EVENT)
                inflightRemove(msgs[i].time);
        return;
    }
    for (std::size_t i = 0; i < msgs.size(); ++i) {
        const GmMessage &msg = msgs[i];
        if (msg.type == GmMessage::MSG_PROGRESS) {
            std::map<std::string, int>::const_iterator it =
                m_leaf_of.find(keyOf(msg.src_x, msg.src_y));
            if (msg.src_x >= 0 && it != m_leaf_of.end()) {
                pthread_mutex_lock(&m_rt_mtx);
                m_unbound.erase(msg.thread);
                pthread_mutex_unlock(&m_rt_mtx);
                writeMessage(m_gms[it->second]->pipe_wr, msg);
            } else {
                // Thread without a (known) chiplet binding: conservative
                // runtime-level bound shared by every GM.
                pthread_mutex_lock(&m_rt_mtx);
                std::pair<double, char> &slot = m_unbound[msg.thread];
                slot.first = std::max(slot.first, msg.time);
                slot.second = static_cast<char>(msg.frozen);
                pthread_mutex_unlock(&m_rt_mtx);
            }
        } else if (msg.type == GmMessage::MSG_EVENT) {
            std::map<std::string, int>::const_iterator it =
                m_leaf_of.find(keyOf(msg.src_x, msg.src_y));
            int target = it == m_leaf_of.end() ? m_root : it->second;
            // Already reserved in the in-flight set at creation time
            // (reserveEvent under the global mutex); do not add twice.
            GmMessage ev = msg;
            pthread_mutex_lock(&m_rt_mtx);
            ev.event_id = m_next_event_id++;
            pthread_mutex_unlock(&m_rt_mtx);
            writeMessage(m_gms[target]->pipe_wr, ev);
        }
    }
    pthread_rwlock_unlock(&m_topo_lock);
}

double GmRuntime::heldMin() {
    // reserveEvent() registers before an event leaves the global lock. The
    // same reservation covers mailbox, pending, migration and sink delivery;
    // acknowledgeDelivered()/stealPending() remove it only after transfer.
    // Scanning every GM's pending list repeats this accounting and serializes
    // the NoI scheduler with all independent GM workers.
    pthread_mutex_lock(&m_rt_mtx);
    double held = m_inflight.empty() ? -1.0 : *m_inflight.begin();
    pthread_mutex_unlock(&m_rt_mtx);
    return held;
}

std::string GmRuntime::debugHeldState() {
    std::string s;
    pthread_rwlock_rdlock(&m_topo_lock);
    for (std::size_t i = 0; i < m_gms.size(); ++i) {
        Gm *gm = m_gms[i];
        pthread_mutex_lock(&gm->mtx);
        if (!gm->pending.empty())
            s += "gm" + std::to_string(gm->id) + ":pending=" +
                 std::to_string(gm->pending.size()) + " ";
        pthread_mutex_unlock(&gm->mtx);
    }
    pthread_rwlock_unlock(&m_topo_lock);
    pthread_mutex_lock(&m_rt_mtx);
    s += "inflight=" + std::to_string(m_inflight.size());
    int n = 0;
    for (std::multiset<double>::const_iterator it = m_inflight.begin();
         it != m_inflight.end() && n < 5; ++it, ++n)
        s += " t=" + std::to_string(logLong(*it));
    pthread_mutex_unlock(&m_rt_mtx);
    return s;
}

void GmRuntime::stealPending(std::vector<NetworkBenchItem> &out) {
    // Collect under each GM's lock, close busy intervals afterwards
    // (closeEventPath re-acquires GM locks along the escalation path).
    std::vector<std::pair<PendingEvent, int> > stolen;
    pthread_rwlock_rdlock(&m_topo_lock);
    for (std::size_t i = 0; i < m_gms.size(); ++i) {
        Gm *gm = m_gms[i];
        pthread_mutex_lock(&gm->mtx);
        for (std::size_t j = 0; j < gm->pending.size(); ++j)
            stolen.push_back(std::make_pair(gm->pending[j], gm->id));
        gm->pending.clear();
        pthread_mutex_unlock(&gm->mtx);
    }
    for (std::size_t i = 0; i < stolen.size(); ++i) {
        out.push_back(stolen[i].first.item);
        inflightRemove(stolen[i].first.item.m_src_cycle);
        // Resolved by the centralized fallback: the event's handling ends
        // here for every GM on its escalation path.
        closeEventPath(stolen[i].first.item, stolen[i].second,
                       stolen[i].first.id);
    }
    pthread_rwlock_unlock(&m_topo_lock);
}

// ---------------------------------------------------------------------------
// GM thread
// ---------------------------------------------------------------------------

void *GmRuntime::gmThreadEntry(void *arg) {
    Gm *gm = static_cast<Gm *>(arg);
    gm->rt->gmThreadMain(gm);
    return NULL;
}

double GmRuntime::computeFrontierLocked(Gm *gm) const {
    double frontier = GMRT_INF;
    if (gm->is_leaf) {
        // Equation 4: min target time over unfrozen member simlets.
        for (std::map<std::string, double>::const_iterator it =
                 gm->member_time.begin();
             it != gm->member_time.end(); ++it) {
            std::map<std::string, char>::const_iterator fz =
                gm->member_frozen.find(it->first);
            if (fz != gm->member_frozen.end() && fz->second) continue;
            frontier = std::min(frontier, it->second);
        }
    } else {
        // Equation 5: min over child GM frontiers.
        for (std::map<int, double>::const_iterator it =
                 gm->child_frontier.begin();
             it != gm->child_frontier.end(); ++it)
            frontier = std::min(frontier, it->second);
    }
    return frontier;
}

void GmRuntime::emitCommits(Gm *gm, std::vector<PendingEvent> &commits) {
    gm->commits += commits.size();
    for (std::size_t i = 0; i < commits.size(); ++i) {
        const NetworkBenchItem &item = commits[i].item;
        // Resolved here: close the busy interval at every GM on the
        // event's escalation path (they stayed busy while it was in their
        // ancestors' hands).
        closeEventPath(item, gm->id, commits[i].id);
        // Track the committed event as in-flight until the sink has
        // delivered it to the NoI commit path, so heldMin() never misses
        // an event that is merely in transit through a pipe.
        GmMessage msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = GmMessage::MSG_COMMIT;
        msg.sender = gm->id;
        msg.commit_level = gm->level;
        msg.commit_leaf = gm->is_leaf ? 1 : 0;
        msg.commit_gm = gm->id;
        msg.src_x = DIM_X(item.m_src);
        msg.src_y = DIM_Y(item.m_src);
        msg.dst_x = DIM_X(item.m_dst);
        msg.dst_y = DIM_Y(item.m_dst);
        msg.time = item.m_src_cycle;
        msg.dst_time = item.m_dst_cycle;
        msg.pac_size = item.m_pac_size;
        msg.desc = item.m_desc;
        queueSink(msg);
    }
    commits.clear();
}

void GmRuntime::sendFrontierUp(Gm *gm, double frontier) {
    if (gm->parent < 0) return;
    GmMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = GmMessage::MSG_FRONTIER;
    msg.sender = gm->id;
    msg.time = frontier;
    writeMessage(m_gms[gm->parent]->pipe_wr, msg);
}

void GmRuntime::refreshGm(Gm *gm) {
    std::vector<PendingEvent> commits;
    pthread_mutex_lock(&gm->mtx);
    double frontier = computeFrontierLocked(gm);
    bool changed = frontier != gm->frontier;
    gm->frontier = frontier;
    double eff = std::min(frontier, unboundMin());
    for (std::size_t i = 0; i < gm->pending.size();) {
        if (gm->pending[i].item.m_src_cycle <= eff + GMRT_EPS) {
            commits.push_back(gm->pending[i]);
            gm->pending.erase(gm->pending.begin() + i);
        } else {
            ++i;
        }
    }
    pthread_mutex_unlock(&gm->mtx);
    emitCommits(gm, commits);  // outside the GM lock
    if (changed) sendFrontierUp(gm, frontier);
}

void GmRuntime::registerEvent(Gm *gm, const GmMessage &msg) {
    // This GM starts handling the event: it is busy from now until the
    // event is finally resolved, even if it escalates it upward.
    openEvent(gm, msg.event_id);

    std::string src = keyOf(msg.src_x, msg.src_y);
    std::string dst = keyOf(msg.dst_x, msg.dst_y);
    bool mine = gm->id == m_root ||
                (gm->coverage.count(src) && gm->coverage.count(dst));
    if (!mine) {
        // Escalate towards the lowest common ancestor (paper Section 5.3).
        // The busy interval stays open here while ancestors handle it.
        writeMessage(m_gms[gm->parent]->pipe_wr, msg);
        return;
    }
    ++gm->events_registered;

    PendingEvent ev;
    ev.id = msg.event_id;
    NetworkBenchItem &item = ev.item;
    item.m_src_cycle = msg.time;
    item.m_dst_cycle = msg.dst_time;
    item.m_id = 1;  // GM-committed marker used by the NoI commit path.
    item.m_src.push_back(msg.src_x);
    item.m_src.push_back(msg.src_y);
    item.m_dst.push_back(msg.dst_x);
    item.m_dst.push_back(msg.dst_y);
    item.m_pac_size = msg.pac_size;
    item.m_desc = msg.desc;

    std::vector<PendingEvent> commits;
    pthread_mutex_lock(&gm->mtx);
    double eff = std::min(gm->frontier, unboundMin());
    if (item.m_src_cycle <= eff + GMRT_EPS) {
        commits.push_back(ev);
    } else {
        gm->pending.push_back(ev);
    }
    pthread_mutex_unlock(&gm->mtx);
    // Registered: from now on the event is visible either as pending
    // (heldMin scans it) or re-added as commit-in-transit by emitCommits.
    emitCommits(gm, commits);
}

void GmRuntime::gmThreadMain(Gm *gm) {
    clock_gettime(CLOCK_MONOTONIC, &gm->t_start);
    refreshGm(gm);  // publish the initial frontier upward

    GmMessage msg;
    struct timespec t0, t1;
    while (readMessage(gm->pipe_rd, msg)) {
        if (msg.type == GmMessage::MSG_SHUTDOWN) break;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        ++gm->messages;
        bool is_event = msg.type == GmMessage::MSG_EVENT;
        if (is_event) {
            unsigned active = ++m_processing, peak = m_peak_processing.load();
            while (peak < active && !m_peak_processing.compare_exchange_weak(peak, active)) {}
        }
        switch (msg.type) {
            case GmMessage::MSG_PROGRESS: {
                std::string member = keyOf(msg.src_x, msg.src_y);
                std::map<std::string, double>::iterator it =
                    gm->member_time.find(member);
                if (it != gm->member_time.end()) {
                    if (msg.time > it->second) it->second = msg.time;
                    gm->member_frozen[member] = static_cast<char>(msg.frozen);
                }
                refreshGm(gm);
                break;
            }
            case GmMessage::MSG_FRONTIER:
                gm->child_frontier[msg.sender] = msg.time;
                refreshGm(gm);
                break;
            case GmMessage::MSG_EVENT:
                registerEvent(gm, msg);
                break;
            default:
                break;
        }
        if (is_event) --m_processing;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        gm->busy_ns += (t1.tv_sec - t0.tv_sec) * 1e9 +
                       (t1.tv_nsec - t0.tv_nsec);
    }
    clock_gettime(CLOCK_MONOTONIC, &gm->t_end);
    // Close busy intervals still open at thread end (events migrated to
    // the next tree incarnation re-open there with fresh ids).
    pthread_mutex_lock(&gm->mtx);
    if (gm->active_events > 0) {
        gm->event_busy_ns += nowNs() - gm->busy_interval_start_ns;
        gm->active_events = 0;
    }
    gm->open_events.clear();
    pthread_mutex_unlock(&gm->mtx);
}

// ---------------------------------------------------------------------------
// Sink thread: serializes committed events into the NoI commit path
// ---------------------------------------------------------------------------

void *GmRuntime::sinkThreadEntry(void *arg) {
    static_cast<GmRuntime *>(arg)->sinkThreadMain();
    return NULL;
}

void GmRuntime::queueSink(const GmMessage &msg) {
    pthread_mutex_lock(&m_sink_mtx);
    m_sink_queue.push_back(msg);
    pthread_cond_signal(&m_sink_cv);
    pthread_mutex_unlock(&m_sink_mtx);
}

void GmRuntime::acknowledgeDelivered(const std::vector<GmCommittedEvent> &events) {
    for (const auto &event : events) inflightRemove(event.item.m_src_cycle);
}

void GmRuntime::sinkThreadMain() {
    bool running = true;
    while (running) {
        std::deque<GmMessage> messages;
        pthread_mutex_lock(&m_sink_mtx);
        if (m_sink_queue.empty()) {
            timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 100000000; // Retry final/all-freeze drains.
            if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&m_sink_cv, &m_sink_mtx, &until);
        }
        messages.swap(m_sink_queue);
        pthread_mutex_unlock(&m_sink_mtx);
        std::vector<GmCommittedEvent> batch;
        for (const auto &msg : messages) {
            if (msg.type == GmMessage::MSG_SHUTDOWN) { running = false; break; }
            GmCommittedEvent ev;
            ev.level = msg.commit_level;
            ev.leaf = msg.commit_leaf != 0;
            ev.gm_id = msg.commit_gm;
            ev.item.m_src_cycle = msg.time;
            ev.item.m_dst_cycle = msg.dst_time;
            ev.item.m_id = 1;
            ev.item.m_src = {msg.src_x, msg.src_y};
            ev.item.m_dst = {msg.dst_x, msg.dst_y};
            ev.item.m_pac_size = msg.pac_size;
            ev.item.m_desc = msg.desc;
            batch.push_back(ev);
        }
        if (m_sink_cb) m_sink_cb(batch);
    }
}
