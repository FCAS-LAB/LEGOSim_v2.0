#include "sim_foundation.h"
#include "mess_queue.h"
#include <cstdlib>
#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>

void sim_foundation::reload_domains() {
    if (requested_workers_ == 0 || partition_path_.empty() || cube_size_ != 2 ||
        configuration::ap().routing_alg() != XY_) return;
    std::ifstream input(partition_path_);
    if (!input) return; // No tree yet: one conservative execution group.
    std::string tag;
    long version;
    if (!(input >> tag >> version) || tag != "version")
        throw std::runtime_error("Invalid NoI domain-map header");
    if (version == partition_version_) return;
    struct Seed { long x, y, domain; };
    std::vector<Seed> seeds;
    Seed seed;
    std::map<long, long> assigned;
    while (input >> seed.x) {
        if (!(input >> seed.y >> seed.domain))
            throw std::runtime_error("Truncated NoI domain map");
        if (seed.x < 0 || seed.y < 0 || seed.x >= ary_size_ || seed.y >= ary_size_ || seed.domain < 0)
            throw std::runtime_error("Invalid NoI domain-map coordinate");
        long id = seed.x * ary_size_ + seed.y;
        if (!assigned.emplace(id, seed.domain).second)
            throw std::runtime_error("Duplicate router in NoI domain map");
        seeds.push_back(seed);
    }
    if (!input.eof()) throw std::runtime_error("Truncated NoI domain map");
    std::map<long, std::vector<long> > groups;
    for (long id : active_router_ids_) {
        long domain = 0, distance = std::numeric_limits<long>::max();
        for (const auto &s : seeds) {
            long d = std::labs(id / ary_size_ - s.x) + std::labs(id % ary_size_ - s.y);
            if (d < distance || (d == distance && s.domain < domain)) {
                domain = s.domain; distance = d;
            }
        }
        groups[domain].push_back(id);
    }
    logical_domain_count_=groups.size();
    router_groups_.clear();
    // Execution tiles do not create GM domains or duplicate physical state.
    // Even one weak-locality GM can use router workers; effects retain the
    // original deterministic router order and a single global clock.
    const size_t grain=std::max<size_t>(1,(active_router_ids_.size()+std::max(1,requested_workers_)-1)/std::max(1,requested_workers_));
    for(auto &group:groups) for(size_t begin=0;begin<group.second.size();begin+=grain)
        router_groups_.emplace_back(group.second.begin()+begin,group.second.begin()+std::min(begin+grain,group.second.size()));
    partition_version_ = version;
    ++partition_loads_;
}

void sim_foundation::advance_router_groups(time_type period) {
    bool safe = requested_workers_ > 0 && cube_size_ == 2 &&
                configuration::ap().routing_alg() == XY_ &&
                configuration::ap().sync_protocol_enable() && proto_engine_.parallelSafe();
    if (restricted_routers_ && !safe) throw std::runtime_error("unsafe protocol in restricted router domain");
    if (!safe) {
        ++serial_rounds_;
        for (long id : active_router_ids_) inter_network_[id].router_sim_pwr(period);
        return;
    }
    // One scheduler thread can apply effects directly in router-id order.
    // Parallel-safe protocols have no same-round cross-router mutations; the
    // buffering/replay cost is useful only when workers actually run together.
    if (!router_pool_ || router_groups_.size() == 1) {
        ++serial_rounds_;
        router_tasks_ += active_router_ids_.size();
        for (long id : active_router_ids_) inter_network_[id].router_sim_pwr(period);
        return;
    }
    auto group_job = [this, period](unsigned group) {
        for (long id : router_groups_[group]) {
            auto &out = router_outputs_[id];
            out.clear();
            router_effects = &out;
            inter_network_[id].router_sim_pwr(period);
            router_effects = nullptr;
        }
    };
    if (router_pool_ && router_groups_.size() > 1) {
        ++parallel_rounds_;
        router_pool_->run(router_groups_.size(), group_job);
    } else {
        ++serial_rounds_;
        for (unsigned i = 0; i < router_groups_.size(); ++i) group_job(i);
    }
    router_tasks_ += active_router_ids_.size();
    // Preserve original router order, including relative order of protocol
    // notifications, credits and wires produced inside each router.
    for (auto &out : router_outputs_) {
        for (auto &effect : out) {
            switch (effect.kind) {
                case RouterEffect::EVENT:
                    mess_queue::wm_pointer().add_message(effect.event); break;
                case RouterEffect::PROTOCOL:
                    proto_engine_.update_trans(effect.time, effect.flit); break;
                case RouterEffect::FINISHED:
                    mess_queue::wm_pointer().TotFin_inc(); break;
            }
        }
        out.clear();
    }
}

void sim_foundation::dump_parallel_stats() const {
    const char *path = std::getenv("LEGOSIM_V2_NOI_STATS");
    if (!path) return;
    std::ofstream out(path);
    out << "physical_router_count " << router_counter_ << "\n"
        << "active_router_count " << active_router_ids_.size() << "\n"
        << "requested_workers " << requested_workers_ << "\n"
        << "pool_workers " << (router_pool_ ? router_pool_->size() : 0) << "\n"
        << "domains " << logical_domain_count_ << "\n"
        << "router_execution_groups " << router_groups_.size() << "\n"
        << "partition_version " << partition_version_ << "\n"
        << "partition_loads " << partition_loads_ << "\n"
        << "parallel_rounds " << parallel_rounds_ << "\n"
        << "serial_rounds " << serial_rounds_ << "\n"
        << "router_tasks " << router_tasks_ << "\n"
        << "network_elapsed_ns " << network_elapsed_ns_ << "\n"
        << "sync_wait_ns " << sync_wait_ns_ << "\n"
        << "network_active_ns " << (network_elapsed_ns_ - sync_wait_ns_) << "\n"
        << "sync_calls " << sync_calls_ << "\n"
        << "peak_active_workers " << (router_pool_ ? router_pool_->peakActive() : 0) << "\n";
}
