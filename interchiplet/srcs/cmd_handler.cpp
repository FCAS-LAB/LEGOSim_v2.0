#include "cmd_handler.h"

#include <cstring>
#include <sstream>
#include <string>

#include "spdlog/spdlog.h"

/**
 * Thread-local GM outbox: filled by handlers while the bridge thread holds
 * the global mutex, flushed (gm_outbox_flush) after the mutex is released.
 */
static thread_local std::vector<GmMessage> tl_gm_outbox;

static long logLong(double value) { return static_cast<long>(value); }

void gm_outbox_flush(SyncStruct* __sync_struct) {
    if (tl_gm_outbox.empty()) return;
    std::vector<GmMessage> msgs;
    msgs.swap(tl_gm_outbox);
    __sync_struct->m_hier_sync_tree.runtime().post(msgs);
}

/**
 * Queue a PROGRESS message (target time + freeze state) for the leaf GM of
 * the given simlet thread.
 */
static void gm_outbox_progress(SyncStruct* __sync_struct, int __thread_id) {
    HierSyncTree& tree = __sync_struct->m_hier_sync_tree;
    if (!tree.runtimeStarted()) return;
    GmMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = GmMessage::MSG_PROGRESS;
    msg.sender = -1;
    msg.thread = __thread_id;
    // Exited threads are reported as frozen: both no longer bound the GM
    // frontiers.
    msg.frozen =
        (tree.threadFrozen(__thread_id) || !tree.threadAlive(__thread_id)) ? 1 : 0;
    msg.time = tree.threadTime(__thread_id);
    msg.src_x = -1;
    msg.src_y = -1;
    tree.memberCoords(__thread_id, &msg.src_x, &msg.src_y);
    tl_gm_outbox.push_back(msg);
}

/**
 * Queue a communication event for the GM hierarchy (resolved at the LCA GM).
 * Reserves the event timestamp in the runtime's in-flight set while the
 * global mutex is still held: heldMin() caps the NoI advance bound, so the
 * NoI can never overtake an event that sits in the outbox awaiting flush.
 */
static void gm_outbox_event(SyncStruct* __sync_struct, const NetworkBenchItem& __item) {
    __sync_struct->m_hier_sync_tree.runtime().reserveEvent(__item.m_src_cycle);
    GmMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = GmMessage::MSG_EVENT;
    msg.sender = -1;
    msg.src_x = DIM_X(__item.m_src);
    msg.src_y = DIM_Y(__item.m_src);
    msg.dst_x = DIM_X(__item.m_dst);
    msg.dst_y = DIM_Y(__item.m_dst);
    msg.time = __item.m_src_cycle;
    msg.dst_time = __item.m_dst_cycle;
    msg.pac_size = __item.m_pac_size;
    msg.desc = __item.m_desc;
    tl_gm_outbox.push_back(msg);
}

void SyncClockStruct::update(int __idx, InterChiplet::InnerTimeType __cycle, SyncStruct *__sync_struct) {
    if (__idx >= 0 && __idx < static_cast<int>(m_cycle_list.size())) {
        InterChiplet::InnerTimeType old_cycle = m_cycle_list[__idx];
        if (__cycle != -1.0) m_cycle_list[__idx] = __cycle;
        // Mirror the thread's target time into the GM-tree frontiers and
        // queue a PROGRESS message for its leaf GM (posted after unlock).
        __sync_struct->m_hier_sync_tree.updateThreadCycle(__idx, m_cycle_list[__idx]);
        gm_outbox_progress(__sync_struct, __idx);

        InterChiplet::InnerTimeType previous = __idx == m_slowest_thread_id
            ? old_cycle : m_cycle_list[m_slowest_thread_id];
        int next = -1;
        for (int i = 0; i < static_cast<int>(m_cycle_list.size()); ++i)
            if (!m_flag_list[i] && (next < 0 || m_cycle_list[i] < m_cycle_list[next])) next = i;
        if (next >= 0) {
            if (next != m_slowest_thread_id || m_cycle_list[next] != previous)
                m_cycle_updated = true;
            m_slowest_thread_id = next;
        }
    }

    // All members must be visible before the physical network can advance.
    if (__sync_struct->m_batch_registering) return;
    bool all_freezed = isAllFreezed();
    if (all_freezed)
        spdlog::debug("[loong] all threads are freezed, m_finished_num: {}, "
                      "m_bench_num: {}, m_noi_freezed: {}",
                      m_finished_num, m_bench_num,
                      __sync_struct->m_noi_freezed);

    HierSyncTree &sync_tree = __sync_struct->m_hier_sync_tree;
    bool runtime_mode = sync_tree.runtimeStarted();

    // The bench list mixes two kinds of records in runtime mode:
    //  - m_id == 1: committed by a GM thread (frontier check already done at
    //    its LCA GM) and ready for the NoI.
    //  - m_id == 0: legacy records (pre-tree, barrier/lock writes) still
    //    gated by the centralized condition.
    bool has_ready = false;
    bool legacy_due = false;
    if (runtime_mode) {
        InterChiplet::InnerTimeType first_legacy = -1.0;
        for (auto &it : __sync_struct->m_bench_list) {
            if (it.second.m_id != 0) {
                has_ready = true;
            } else if (first_legacy < 0) {
                first_legacy = it.first;
            }
            if (has_ready && first_legacy >= 0) break;
        }
        legacy_due = first_legacy >= 0 && m_cycle_list[m_slowest_thread_id] > first_legacy;
    }

    bool trigger;
    if (runtime_mode && !all_freezed) {
        trigger = has_ready ||
                  (m_cycle_updated && (legacy_due || m_finished_num < m_bench_num));
    } else {
        trigger = all_freezed ||
                  (m_cycle_updated && !__sync_struct->m_bench_list.empty() &&
                   m_cycle_list[m_slowest_thread_id] > __sync_struct->m_bench_list.begin()->first) ||
                  (m_cycle_updated && __sync_struct->m_bench_list.empty() &&
                   m_finished_num < m_bench_num);
    }

#ifdef INTERCHIPLET_DISTRIBUTED
    // A NoI notification can release a remote sender while other packets
    // remain in flight. It must receive another conservative bound even if
    // the cached slowest runnable simlet has not changed since the last step.
    // The normal bound calculation below is retained; no watermark is raised.
    if (__idx < 0 && __sync_struct->m_noi_freezed && m_finished_num < m_bench_num)
        trigger = true;
#endif

    // Deferred final drain: the last simlet exited while GM-runtime events
    // were still in transit. Retried on every update (the sink callback
    // calls update(-1) after each delivery) until everything has landed.
    if (m_final_noi_pending) {
        std::vector<NetworkBenchItem> stolen;
        sync_tree.runtime().stealPending(stolen);
        for (std::size_t i = 0; i < stolen.size(); ++i) {
            stolen[i].m_id = 1;
            sync_tree.noteStolenCommit(stolen[i].m_src, stolen[i].m_dst,
                                       stolen[i].m_src_cycle);
            __sync_struct->m_bench_list.insert(stolen[i]);
        }
        if (sync_tree.runtime().heldMin() < 0) {
            if (!__sync_struct->m_bench_list.empty()) {
                long clamped = 0;
                __sync_struct->m_bench_list.dumpBench(
                    __sync_struct->m_noi_bench_file_name, 1.0,
                    __sync_struct->m_noi_cycle, &clamped);
                for (long i = 0; i < clamped; ++i) sync_tree.noteLateClamp();
                m_bench_num += __sync_struct->m_bench_list.size();
                __sync_struct->m_bench_list.clear();
            }
            InterChiplet::sendSyncCmd(__sync_struct->m_noi_stdin_fd,
                                      __sync_struct->m_noi_cycle, 0);
            m_final_noi_pending = false;
        }
        return;
    }

    if (runtime_mode && all_freezed && __sync_struct->m_noi_freezed) {
        // Everyone stalled: withdraw events still pending inside the GM
        // threads so the NoI can drain without bound (liveness fallback,
        // identical to the centralized all-freeze behavior). Done before
        // the gate below so the gate sees the stolen records.
        std::vector<NetworkBenchItem> stolen;
        sync_tree.runtime().stealPending(stolen);
        for (std::size_t i = 0; i < stolen.size(); ++i) {
            stolen[i].m_id = 1;
            sync_tree.noteStolenCommit(stolen[i].m_src, stolen[i].m_dst,
                                       stolen[i].m_src_cycle);
            __sync_struct->m_bench_list.insert(stolen[i]);
        }
        InterChiplet::InnerTimeType drain_held = sync_tree.runtime().heldMin();
        if (drain_held >= 0) {
            // Events are still in transit through GM/sink pipes: an
            // unbounded NoI drain now would let the NoI overtake (or even
            // terminate before) those events. Postpone; the sink delivery
            // re-invokes update(-1).
            spdlog::warn("[gm-runtime] all-freeze drain postponed: heldMin={} {}",
                         logLong(drain_held), sync_tree.runtime().debugHeldState());
            return;
        }
    }

    if (trigger &&
        (__sync_struct->m_bench_list.size() > 0 || m_finished_num < m_bench_num) &&
        __sync_struct->m_noi_freezed) {
        InterChiplet::InnerTimeType noi_bound =
            all_freezed ? 0 : m_cycle_list[m_slowest_thread_id];

        if (runtime_mode && !all_freezed) {
            // Dump GM-committed records plus (when due) the legacy records;
            // everything still held caps the NoI advance bound so the NoI
            // never overtakes an uncommitted event.
            InterChiplet::InnerTimeType hold_min = -1.0;
            long clamped = 0;
            std::size_t dumped = __sync_struct->m_bench_list.dumpBenchIf(
                __sync_struct->m_noi_bench_file_name, 1.0,
                [legacy_due](const NetworkBenchItem &item) {
                    return item.m_id != 0 || legacy_due;
                },
                &hold_min, __sync_struct->m_noi_cycle, &clamped);
            for (long i = 0; i < clamped; ++i) sync_tree.noteLateClamp();
            if (dumped > 0) {
                spdlog::info("Dump {} bench records (GM-tree commit).", dumped);
                m_bench_num += dumped;
            }
            if (hold_min >= 0 && hold_min < noi_bound) noi_bound = hold_min;
            InterChiplet::InnerTimeType gm_held = sync_tree.runtime().heldMin();
            if (gm_held >= 0 && gm_held < noi_bound) noi_bound = gm_held;
            if (noi_bound <= 0) {
                // Bound 0 means "drain without limit" to the NoI and may
                // terminate it. Nothing can safely advance yet: postpone the
                // NoI step until the bound becomes positive.
                spdlog::warn(
                    "[gm-runtime] NoI step postponed: slowest={} hold_min={} "
                    "gm_held={} {}",
                    logLong(m_cycle_list[m_slowest_thread_id]), logLong(hold_min),
                    logLong(gm_held),
                    sync_tree.runtime().debugHeldState());
                return;
            }
        } else if (!__sync_struct->m_bench_list.empty()) {
            spdlog::debug("[loong] begin to dump bench records.");
            long clamped = 0;
            __sync_struct->m_bench_list.dumpBench(
                __sync_struct->m_noi_bench_file_name, 1.0,
                runtime_mode ? __sync_struct->m_noi_cycle : -1.0, &clamped);
            for (long i = 0; i < clamped; ++i) sync_tree.noteLateClamp();
            spdlog::info("Dump {} bench records.", __sync_struct->m_bench_list.size());
            m_bench_num += __sync_struct->m_bench_list.size();
            __sync_struct->m_bench_list.clear();
        }

        InterChiplet::sendSyncCmd(__sync_struct->m_noi_stdin_fd, __sync_struct->m_noi_cycle,
                                  noi_bound);
        m_cycle_updated = false;
        __sync_struct->m_noi_freezed = false;
    }

}

void SyncClockStruct::exitThread(int __idx, SyncStruct *__sync_struct) {
    if (__idx >= 0 && __idx < static_cast<int>(m_flag_list.size())) {
        m_flag_list[__idx] = 1;
        __sync_struct->m_hier_sync_tree.markThreadExited(__idx);
        gm_outbox_progress(__sync_struct, __idx);
    }
    exit_threads_num++;
    if (exit_threads_num == m_cycle_list.size()) {
        // Withdraw events still pending in the GM threads and flush every
        // record before draining the NoI without bound.
        if (__sync_struct->m_hier_sync_tree.runtimeStarted()) {
            std::vector<NetworkBenchItem> stolen;
            __sync_struct->m_hier_sync_tree.runtime().stealPending(stolen);
            for (std::size_t i = 0; i < stolen.size(); ++i) {
                stolen[i].m_id = 1;
                __sync_struct->m_hier_sync_tree.noteStolenCommit(
                    stolen[i].m_src, stolen[i].m_dst, stolen[i].m_src_cycle);
                __sync_struct->m_bench_list.insert(stolen[i]);
            }
            if (__sync_struct->m_hier_sync_tree.runtime().heldMin() >= 0) {
                // Events still in transit through GM/sink pipes: defer the
                // unbounded drain until the sink has delivered them (the
                // sink callback re-invokes update(-1)).
                m_final_noi_pending = true;
                return;
            }
        }
        if (!__sync_struct->m_bench_list.empty()) {
            long clamped = 0;
            __sync_struct->m_bench_list.dumpBench(
                __sync_struct->m_noi_bench_file_name, 1.0,
                __sync_struct->m_hier_sync_tree.runtimeStarted()
                    ? __sync_struct->m_noi_cycle
                    : -1.0,
                &clamped);
            for (long i = 0; i < clamped; ++i)
                __sync_struct->m_hier_sync_tree.noteLateClamp();
            m_bench_num += __sync_struct->m_bench_list.size();
            __sync_struct->m_bench_list.clear();
        }
        InterChiplet::sendSyncCmd(__sync_struct->m_noi_stdin_fd, __sync_struct->m_noi_cycle, 0);
    } else {
        update(__idx, -1.0, __sync_struct);
    }
}

static void release_command(const InterChiplet::SyncCommand &cmd,
                            InterChiplet::InnerTimeType end_cycle, SyncStruct *sync) {
    sync->m_cycle_struct.release(cmd.m_src_thread_id);
    sync->m_hier_sync_tree.setThreadFrozen(cmd.m_src_thread_id,false);
    spdlog::debug("Release simulation thread {} at cycle {}.",cmd.m_src_thread_id,end_cycle);
    sync->m_cycle_struct.update(cmd.m_src_thread_id,end_cycle,sync);
    InterChiplet::sendSyncCmd(cmd.m_stdin_fd,end_cycle,end_cycle+sync->progressPeriod(cmd.m_src_thread_id));
}

static void complete_command(const InterChiplet::SyncCommand &cmd,
                             InterChiplet::InnerTimeType end_cycle, SyncStruct *sync) {
    if (!cmd.m_batch_member) { release_command(cmd,end_cycle,sync); return; }
    auto &batch=sync->m_batches.at(cmd.m_src_thread_id);
    if (batch.remaining<=0) std::abort();
    batch.end_cycle=std::max(batch.end_cycle,end_cycle);
    --batch.remaining;
    spdlog::debug("Batch member done thread {} remaining {} at cycle {}.",
                  cmd.m_src_thread_id,batch.remaining,end_cycle);
    if (!batch.remaining && !sync->m_batch_registering)
        release_command(batch.command,batch.end_cycle,sync);
}

void handle_batch_cmd(const InterChiplet::SyncCommand &cmd, SyncStruct *sync) {
    auto &batch=sync->m_batches[cmd.m_src_thread_id];
    if (batch.remaining || cmd.m_peers.empty()) std::abort();
    batch.remaining=cmd.m_peers.size();batch.end_cycle=cmd.m_cycle1;batch.command=cmd;
    sync->m_batch_registering=true;
    sync->m_cycle_struct.freeze(cmd.m_src_thread_id);
    sync->m_hier_sync_tree.setThreadFrozen(cmd.m_src_thread_id,true,true);
    spdlog::debug("Batch begin thread {} members {} cycle {}.",cmd.m_src_thread_id,batch.remaining,cmd.m_cycle1);
    for (const auto &peer:cmd.m_peers) {
        InterChiplet::SyncCommand child=cmd;
        child.m_peers.clear();child.m_batch_member=true;
        child.m_src=cmd.m_src;child.m_dst={peer.x,peer.y};
        child.m_nbytes=peer.bytes;child.m_pac_size=(peer.bytes-1)/PAC_PAYLOAD_BYTE+2;
        if (cmd.m_type==InterChiplet::SC_READ_BATCH) {
            child.m_type=InterChiplet::SC_READ;
            std::swap(child.m_src,child.m_dst);
            handle_read_cmd(child,sync);
        } else {
            child.m_type=InterChiplet::SC_WRITE;
            handle_write_cmd(child,sync);
        }
    }
    sync->m_batch_registering=false;
    if (!batch.remaining) release_command(batch.command,batch.end_cycle,sync);
    else sync->m_cycle_struct.update(cmd.m_src_thread_id,cmd.m_cycle1,sync);
}

void handle_cycle_cmd(const InterChiplet::SyncCommand &__cmd, SyncStruct *__sync_struct) {
    if (__cmd.m_src_thread_id != __sync_struct->m_noi_thread_i &&
        __cmd.m_src_thread_id != __sync_struct->m_shared_mem_thread_i) {
        __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
        InterChiplet::sendSyncCmd(__cmd.m_stdin_fd, __cmd.m_cycle1, __cmd.m_cycle1 + __sync_struct->progressPeriod(__cmd.m_src_thread_id));
        __sync_struct->m_cycle_struct.update(__cmd.m_src_thread_id, __cmd.m_cycle1, __sync_struct);
    } else if (__cmd.m_src_thread_id == __sync_struct->m_noi_thread_i) {
        __sync_struct->m_noi_cycle = __cmd.m_cycle1;
        
        std::vector<NetworkDelayItem> delay_items = __sync_struct->m_delay_list.loadDelayInfo(__sync_struct->m_noi_trace_file_name, 1.0);
        spdlog::info("Load {} delay records.", delay_items.size());
        
        for (auto &item : delay_items) {
            if (item.m_desc == 0) {
                InterChiplet::SyncCommand cmd;
                cmd.m_src = item.m_src;
                cmd.m_dst = item.m_dst;
                cmd.m_pac_size = item.m_size;
                
                if (item.m_delay_list[0] == 0.0) {
                    __sync_struct->m_cycle_struct.m_finished_num++;
                    // Retry the FIFO head even if this notification belongs
                    // to a later, differently sized packet on another VC.
                    if (!__sync_struct->m_comm_struct.pendingReadForFlow(item.m_src,item.m_dst,cmd) ||
                        !__sync_struct->m_delay_list.hasDelayInfo(cmd)) continue;
                    cmd = __sync_struct->m_comm_struct.popMatchRead(cmd);
                } else if (item.m_delay_list[1] == 0.0) {
                    cmd = __sync_struct->m_comm_struct.popMatchWrite(cmd);
                } else {
                    spdlog::error("Invalid delay info with pac delay {} and {}.", item.m_delay_list[0], item.m_delay_list[1]);
                    continue;
                }
                
                InterChiplet::InnerTimeType end_cycle = __sync_struct->m_delay_list.getEndCycle(cmd);
                complete_command(cmd,end_cycle,__sync_struct);
            }
        }
        
        __sync_struct->m_hier_sync_tree.noteNetworkProgress(__cmd.m_cycle1);
        __sync_struct->m_noi_freezed = true;
        __sync_struct->m_noi_stdin_fd = __cmd.m_stdin_fd;
        __sync_struct->m_cycle_struct.update(-1, -1.0, __sync_struct);
    }
}

void handle_pipe_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    bool is_normal_file = false;
    if (__cmd.m_type == InterChiplet::SyncCommType::SC_SEND) {
        if (__sync_struct->m_comm_struct.hasMatchReceive(__cmd)) {
            __sync_struct->m_comm_struct.popMatchReceive(__cmd);
            spdlog::debug("{} pair with RECEIVE command.", dumpCmd(__cmd));
        } else {
            __sync_struct->m_comm_struct.insertSend(__cmd);
            is_normal_file = true;
            spdlog::debug("{} register SEND command.", dumpCmd(__cmd));
        }
    } else if (__cmd.m_type == InterChiplet::SyncCommType::SC_RECEIVE) {
        if (__sync_struct->m_comm_struct.hasMatchSend(__cmd)) {
            __sync_struct->m_comm_struct.popMatchSend(__cmd);
            is_normal_file = true;
            spdlog::debug("{} pair with SEND command.", dumpCmd(__cmd));
        } else {
            __sync_struct->m_comm_struct.insertReceive(__cmd);
            spdlog::debug("{} register RECEIVE command.", dumpCmd(__cmd));
            __sync_struct->m_cycle_struct.freeze(__cmd.m_src_thread_id);
            __sync_struct->m_hier_sync_tree.setThreadFrozen(__cmd.m_src_thread_id, true);
            spdlog::debug("Freeze simulation thread {} in pipe handler.", __cmd.m_src_thread_id);
            __sync_struct->m_cycle_struct.update(__cmd.m_src_thread_id, -1.0, __sync_struct);
        }
    }

    std::string file_name = InterChiplet::pipeName(__cmd.m_src, __cmd.m_dst);
    if (is_normal_file) file_name += ".txt";

    if (access(file_name.c_str(), F_OK) == -1) {
        if (is_normal_file) {
            int fd = open(file_name.c_str(), O_RDWR | O_CREAT, 0664);
            if (fd == -1) {
                spdlog::error("{} Cannot create file {}.", dumpCmd(__cmd), file_name);
            } else {
                close(fd);
                __sync_struct->m_pipe_struct.insert(file_name);
                spdlog::debug("{} Create file {}.", dumpCmd(__cmd), file_name);
            }
        } else {
            if (mkfifo(file_name.c_str(), 0664) == -1 && errno != EEXIST) {
                spdlog::error("{} Cannot create pipe file {}.", dumpCmd(__cmd), file_name);
            } else {
                __sync_struct->m_pipe_struct.insert(file_name);
                spdlog::debug("{} Create pipe file {}.", dumpCmd(__cmd), file_name);
            }
        }
    } else {
        __sync_struct->m_pipe_struct.insert(file_name);
        spdlog::debug("{} Reuse exist {} {}.", dumpCmd(__cmd), is_normal_file ? "file" : "pipe file", file_name);
    }

    std::string resp_file_name = "../" + file_name;
    InterChiplet::sendResultCmd(__cmd.m_stdin_fd, {resp_file_name});
}

void handle_barrier_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    int uid = DIM_X(__cmd.m_dst);
    int count = __cmd.m_nbytes;

    __sync_struct->m_barrier_struct.insertBarrier(uid, count, __cmd);
    
    if (__sync_struct->m_barrier_struct.overflow(uid)) {
        for (auto& item : __sync_struct->m_barrier_struct.barrierCmd(uid)) {
            InterChiplet::sendResultCmd(item.m_stdin_fd);
        }
        __sync_struct->m_barrier_struct.reset(uid);
        spdlog::debug("{} Register BARRIER command. Barrier overflow.", dumpCmd(__cmd));
    } else {
        spdlog::debug("{} Register BARRIER command.", dumpCmd(__cmd));
    }
}

void handle_lock_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    int uid = DIM_X(__cmd.m_dst);

    if (__sync_struct->m_lock_struct.isLocked(uid)) {
        if (__sync_struct->m_lock_struct.hasLastCmd(uid) && (__sync_struct->m_lock_struct.getLastCmd(uid).m_src == __cmd.m_src)) {
            spdlog::debug("{} Mutex {} has been locked by the same source. Do nothing.", dumpCmd(__cmd), uid);
            InterChiplet::sendResultCmd(__cmd.m_stdin_fd);
        } else {
            __sync_struct->m_lock_struct.insertLockCmd(uid, __cmd);
            spdlog::debug("{} Register LOCK command to wait UNLOCK command.", dumpCmd(__cmd));
        }
    } else {
        if (__sync_struct->m_delay_list.hasLock(__cmd.m_dst)) {
            if (__sync_struct->m_delay_list.frontLockSrc(__cmd.m_dst) == __cmd.m_src) {
                __sync_struct->m_lock_struct.lock(uid, __cmd);
                spdlog::debug("{} Lock mutex {}.", dumpCmd(__cmd), uid);
                InterChiplet::sendResultCmd(__cmd.m_stdin_fd);
                __sync_struct->m_delay_list.popLock(__cmd.m_dst);
            } else {
                __sync_struct->m_lock_struct.insertLockCmd(uid, __cmd);
                spdlog::debug("{} Register LOCK command to wait correct order.", dumpCmd(__cmd));
            }
        } else {
            __sync_struct->m_lock_struct.lock(uid, __cmd);
            spdlog::debug("{} Lock mutex {}.", dumpCmd(__cmd), uid);
            InterChiplet::sendResultCmd(__cmd.m_stdin_fd);
        }
    }
}

void handle_unlock_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    int uid = DIM_X(__cmd.m_dst);

    if (__sync_struct->m_lock_struct.isLocked(uid)) {
        __sync_struct->m_lock_struct.unlock(uid, __cmd);
        spdlog::debug("{} Unlock mutex {}.", dumpCmd(__cmd), uid);
        InterChiplet::sendResultCmd(__cmd.m_stdin_fd);

        if (__sync_struct->m_delay_list.hasLock(__cmd.m_dst)) {
            InterChiplet::AddrType order_src = __sync_struct->m_delay_list.frontLockSrc(__cmd.m_dst);
            if (__sync_struct->m_lock_struct.hasLockCmd(uid, order_src)) {
                InterChiplet::SyncCommand lock_cmd = __sync_struct->m_lock_struct.popLockCmd(uid, order_src);
                __sync_struct->m_lock_struct.lock(uid, lock_cmd);
                spdlog::debug("\t{} Lock mutex {}.", dumpCmd(lock_cmd), uid);
                InterChiplet::sendResultCmd(lock_cmd.m_stdin_fd);
                __sync_struct->m_delay_list.popLock(__cmd.m_dst);
            }
        } else {
            if (__sync_struct->m_lock_struct.hasLockCmd(uid)) {
                InterChiplet::SyncCommand lock_cmd = __sync_struct->m_lock_struct.popLockCmd(uid);
                __sync_struct->m_lock_struct.lock(uid, lock_cmd);
                spdlog::debug("\t{} Lock mutex {}.", dumpCmd(lock_cmd), uid);
                InterChiplet::sendResultCmd(lock_cmd.m_stdin_fd);
            }
        }
    } else {
        spdlog::debug("{} Mutex {} has not locked. Do nothing.", dumpCmd(__cmd), uid);
        InterChiplet::sendResultCmd(__cmd.m_stdin_fd);
    }
}

void handle_launch_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    if (__sync_struct->m_delay_list.hasLaunch(__cmd.m_dst) && 
        __sync_struct->m_delay_list.frontLaunchSrc(__cmd.m_dst) != __cmd.m_src) {
        __sync_struct->m_launch_struct.insertLaunch(__cmd);
        spdlog::debug("{} Register LAUNCH command to pair with WAITLAUNCH command.", dumpCmd(__cmd));
        return;
    }

    bool has_waitlaunch_cmd = __sync_struct->m_launch_struct.hasMatchWaitlaunch(__cmd);
    InterChiplet::SyncCommand waitlaunch_cmd = __sync_struct->m_launch_struct.popMatchWaitlaunch(__cmd);

    if (!has_waitlaunch_cmd) {
        __sync_struct->m_launch_struct.insertLaunch(__cmd);
        spdlog::debug("{} Register LAUNCH command to pair with WAITLAUNCH command.", dumpCmd(__cmd));
    } else {
        __sync_struct->m_delay_list.popLaunch(__cmd.m_dst);
        spdlog::debug("{} Pair with WAITLAUNCH command.", dumpCmd(__cmd));
        InterChiplet::sendResultCmd(__cmd.m_stdin_fd);
        InterChiplet::sendResultCmd(waitlaunch_cmd.m_stdin_fd, {DIM_X(__cmd.m_src), DIM_Y(__cmd.m_src)});
    }
}

void handle_waitlaunch_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    InterChiplet::SyncCommand cmd = __cmd;

    if (__sync_struct->m_delay_list.hasLaunch(cmd.m_dst)) {
        cmd.m_src = __sync_struct->m_delay_list.frontLaunchSrc(cmd.m_dst);
    }

    bool has_launch_cmd = __sync_struct->m_launch_struct.hasMatchLaunch(cmd);
    InterChiplet::SyncCommand launch_cmd = __sync_struct->m_launch_struct.popMatchLaunch(cmd);

    if (!has_launch_cmd) {
        __sync_struct->m_launch_struct.insertWaitlaunch(__cmd);
        spdlog::debug("{} Register WAITLAUNCH command to pair with LAUNCH command.", dumpCmd(cmd));
    } else {
        __sync_struct->m_delay_list.popLaunch(cmd.m_dst);
        spdlog::debug("{} Pair with LAUNCH command from {},{} to {},{}.", dumpCmd(cmd),
                      DIM_X(launch_cmd.m_src), DIM_Y(launch_cmd.m_src), DIM_X(launch_cmd.m_dst), DIM_Y(launch_cmd.m_dst));
        InterChiplet::sendResultCmd(launch_cmd.m_stdin_fd);
        InterChiplet::sendResultCmd(cmd.m_stdin_fd, {DIM_X(launch_cmd.m_src), DIM_Y(launch_cmd.m_src)});
    }
}

void handle_read_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    spdlog::debug("{}", dumpCmd(__cmd));
    if (__sync_struct->m_delay_list.hasDelayInfo(__cmd)) {
        InterChiplet::InnerTimeType end_cycle = __sync_struct->m_delay_list.getEndCycle(__cmd);
        complete_command(__cmd,end_cycle,__sync_struct);
        return;
    }

    __sync_struct->m_comm_struct.insertRead(__cmd);
    __sync_struct->m_cycle_struct.freeze(__cmd.m_src_thread_id);
    __sync_struct->m_hier_sync_tree.setThreadFrozen(__cmd.m_src_thread_id, true, __cmd.m_desc == 0);
    spdlog::debug("Freeze simulation thread {} at cycle {}.", __cmd.m_src_thread_id, __cmd.m_cycle1);
    __sync_struct->m_cycle_struct.update(__cmd.m_src_thread_id, __cmd.m_cycle1, __sync_struct);
}

void handle_barrier_write_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    int uid = DIM_X(__cmd.m_dst);
    int count = __cmd.m_desc & 0xFFFF;

    NetworkBenchItem bench_item(__cmd);
    __sync_struct->m_bench_list.insert(bench_item);
    __sync_struct->m_barrier_timing_struct.insertBarrier(uid, count, __cmd);

    if (__sync_struct->m_barrier_timing_struct.overflow(uid)) {
        InterChiplet::InnerTimeType barrier_cycle = __sync_struct->m_delay_list.getBarrierCycle(__sync_struct->m_barrier_timing_struct.barrierCmd(uid));
        spdlog::debug("{} Barrier overflow at {} cycle.", dumpCmd(__cmd), static_cast<InterChiplet::TimeType>(barrier_cycle));

        InterChiplet::SyncCommand sync_cmd = __cmd;
        sync_cmd.m_cycle1 = barrier_cycle;

        for (auto& item : __sync_struct->m_barrier_timing_struct.barrierCmd(uid)) {
            CmdDelayPair end_cycle = __sync_struct->m_delay_list.getEndCycle(item, sync_cmd);
            spdlog::debug("\t{} Transaction ends at {} cycle.", dumpCmd(item), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle)));
            InterChiplet::sendSyncCmd(item.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle) * item.m_clock_rate));
        }
        __sync_struct->m_barrier_timing_struct.reset(uid);
    } else {
        spdlog::debug("{} Register WRITE command with BARRIER flag.", dumpCmd(__cmd));
    }
}

void handle_lock_write_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    int uid = DIM_X(__cmd.m_dst);
    NetworkBenchItem bench_item(__cmd);
    __sync_struct->m_bench_list.insert(bench_item);

    if (__sync_struct->m_lock_timing_struct.isLocked(uid)) {
        if (__sync_struct->m_lock_timing_struct.hasLastCmd(uid) && (__sync_struct->m_lock_timing_struct.getLastCmd(uid).m_src == __cmd.m_src)) {
            CmdDelayPair end_cycle = __sync_struct->m_delay_list.getEndCycle(__cmd, __cmd);
            spdlog::debug("{} Transaction ends at {} cycle.", dumpCmd(__cmd), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle)));
            InterChiplet::sendSyncCmd(__cmd.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle) * __cmd.m_clock_rate));
        } else {
            __sync_struct->m_lock_timing_struct.insertLockCmd(uid, __cmd);
            spdlog::debug("{} Register WRITE command with LOCK flag.", dumpCmd(__cmd));
        }
    } else {
        InterChiplet::SyncCommand last_cmd = __sync_struct->m_lock_timing_struct.hasLastCmd(uid) ? __sync_struct->m_lock_timing_struct.getLastCmd(uid) : __cmd;
        CmdDelayPair end_cycle = __sync_struct->m_delay_list.getEndCycle(__cmd, last_cmd);

        InterChiplet::SyncCommand sync_cmd = __cmd;
        sync_cmd.m_cycle1 = DST_DELAY(end_cycle);

        __sync_struct->m_lock_timing_struct.lock(uid, sync_cmd);
        spdlog::debug("{} Transaction ends at {} cycle.", dumpCmd(__cmd), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle)));
        InterChiplet::sendSyncCmd(__cmd.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle) * __cmd.m_clock_rate));
    }
}

void handle_unlock_write_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    int uid = DIM_X(__cmd.m_dst);
    NetworkBenchItem bench_item(__cmd);
    __sync_struct->m_bench_list.insert(bench_item);

    if (__sync_struct->m_lock_timing_struct.isLocked(uid)) {
        InterChiplet::SyncCommand last_cmd = __sync_struct->m_lock_timing_struct.hasLastCmd(uid) ? __sync_struct->m_lock_timing_struct.getLastCmd(uid) : __cmd;
        CmdDelayPair end_cycle = __sync_struct->m_delay_list.getEndCycle(__cmd, last_cmd);

        InterChiplet::SyncCommand sync_cmd = __cmd;
        sync_cmd.m_cycle1 = DST_DELAY(end_cycle);

        __sync_struct->m_lock_timing_struct.unlock(uid, sync_cmd);
        spdlog::debug("{} Transaction ends at {} cycle.", dumpCmd(__cmd), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle)));
        InterChiplet::sendSyncCmd(__cmd.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle) * __cmd.m_clock_rate));

        if (__sync_struct->m_lock_timing_struct.hasLockCmd(uid)) {
            InterChiplet::SyncCommand lock_cmd = __sync_struct->m_lock_timing_struct.popLockCmd(uid);
            CmdDelayPair end_cycle_lock = __sync_struct->m_delay_list.getEndCycle(lock_cmd, sync_cmd);

            InterChiplet::SyncCommand sync_cmd_lock = lock_cmd;
            sync_cmd_lock.m_cycle1 = DST_DELAY(end_cycle_lock);

            __sync_struct->m_lock_timing_struct.lock(uid, sync_cmd_lock);
            spdlog::debug("\t{} Transaction ends at {} cycle.", dumpCmd(lock_cmd), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle_lock)));
            InterChiplet::sendSyncCmd(lock_cmd.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle_lock) * lock_cmd.m_clock_rate));
        }
    } else {
        CmdDelayPair end_cycle = __sync_struct->m_delay_list.getEndCycle(__cmd, __cmd);
        spdlog::debug("{} Transaction ends at {} cycle.", dumpCmd(__cmd), static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle)));
        InterChiplet::sendSyncCmd(__cmd.m_stdin_fd, static_cast<InterChiplet::TimeType>(SRC_DELAY(end_cycle) * __cmd.m_clock_rate));
    }
}

void handle_write_cmd(const InterChiplet::SyncCommand& __cmd, SyncStruct* __sync_struct) {
    __sync_struct->m_hier_sync_tree.recordCommand(__cmd);
    if (__cmd.m_desc & InterChiplet::SPD_BARRIER) {
        return handle_barrier_write_cmd(__cmd, __sync_struct);
    } else if (__cmd.m_desc & InterChiplet::SPD_LOCK) {
        return handle_lock_write_cmd(__cmd, __sync_struct);
    } else if (__cmd.m_desc & InterChiplet::SPD_UNLOCK) {
        return handle_unlock_write_cmd(__cmd, __sync_struct);
    }

    spdlog::debug("{}", dumpCmd(__cmd));
    __sync_struct->m_comm_struct.insertWrite(__cmd);
    if (__cmd.m_desc==0) __sync_struct->m_delay_list.registerNormalWrite(__cmd);
    NetworkBenchItem bench_item(__cmd);
    bench_item.m_id = 0;
    if (__sync_struct->m_hier_sync_tree.runtimeStarted()) {
        // Hand the event to the GM hierarchy: the leaf GM of the source
        // escalates it to the LCA, which commits it once its own frontier
        // reaches the event timestamp.
        gm_outbox_event(__sync_struct, bench_item);
    } else {
        __sync_struct->m_bench_list.insert(bench_item);
    }
    __sync_struct->m_cycle_struct.freeze(__cmd.m_src_thread_id);
    __sync_struct->m_hier_sync_tree.setThreadFrozen(__cmd.m_src_thread_id, true, __cmd.m_desc == 0);
    spdlog::debug("Freeze simulation thread {} at cycle {}.", __cmd.m_src_thread_id, __cmd.m_cycle1);
    __sync_struct->m_cycle_struct.update(__cmd.m_src_thread_id, __cmd.m_cycle1, __sync_struct);
}
