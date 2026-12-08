
#include "sim_protoengine.h"

#include "mess_queue.h"
#include "sim_foundation.h"

/// changed by loong at 2026-3-3
#include <fcntl.h>
#include <sstream>
#include <stdexcept>
#include <cmath>

#define SPD_LAUNCH 0x10000
#define SPD_BARRIER 0x20000
#define SPD_LOCK 0x40000
#define SPD_UNLOCK 0x80000
#define SPD_BARRIER_COUNT_MASK 0x0FFFF

SPacket ProtoEngine::add_trans(const ProtoPacket& trans) {
    ProtoStateMachine sm(trans);
    sm.status = ProtoStateMachine::DATA_TRANS;

    // Generate first packet.
    SPacket packet;
    packet.startTime = trans.srcTime;
    packet.sourceAddress = trans.sourceAddress;
    packet.destinationAddress = trans.destinationAddress;
    if (sm.protoDesc & (SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)) {
        for (int i = 0; i < packet.destinationAddress.size(); i++) {
            packet.destinationAddress[i] = 0;
        }
    }
    packet.packetSize = trans.packetSize;
    packet.id = trans.id;

    trans_list_.push_back(sm);

    return packet;
}

void ProtoEngine::note_injected(time_type a, const flit_template &flit) {
    const auto trans = get_trans(flit.getPacketId());
    if (trans == trans_list_.end()) throw std::runtime_error("Unknown injected transaction");
    // ACK protocols change state on receipt, never while injecting the data/ACK.
    if (trans->protoDesc & (SPD_LAUNCH | SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)) return;
    update_trans(a, flit);
}

void ProtoEngine::update_trans(time_type a, const flit_template& flit) {
    if (defer_protocol(a, flit)) return;
    std::vector<ProtoStateMachine>::iterator trans_it = get_trans(flit.getPacketId());

    // trans_it->packetDelay.push_back(flit.send_finish_time() - flit.start_time());
    // trans_it->packetDelay.push_back(a - flit.start_time());

    if (trans_it->protoDesc & (SPD_LAUNCH | SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)) { // Launch
        if (trans_it->packetDelay.empty()) trans_it->packetDelay.resize(2, 0.0);
        update_trans_ack_at_receive_time(a, *trans_it);
    } else {
        update_trans_normal(a, *trans_it);
    }
    // std::cout << "[loong] Inside update_trans(), trans id: " << trans_it->id << ", with status: " << trans_it->status << ", with startTime: " << (long)trans_it->srcTime << std::endl;
    if (trans_it->status == ProtoStateMachine::INJECTED || trans_it->status == ProtoStateMachine::DONE) {
        // std::cout << "[loong] dump delay info at stage " << (trans_it->status == ProtoStateMachine::INJECTED ? "INJECTED" : "DONE") << ", with startTime: " << (long)trans_it->srcTime << std::endl;
        sim_foundation::wsf().setStopFlag();
        // static ofstream ofs(configuration::wap().delayinfo_fname().c_str());
        std::stringstream ss;
        if (trans_it->status == ProtoStateMachine::INJECTED) {
            trans_it->packetDelay.push_back(flit.send_finish_time() - flit.start_time());
            trans_it->packetDelay.push_back(0.0);
        } else {
            trans_it->packetDelay[0] = 0.0;
            trans_it->packetDelay[1] = a - ((trans_it->protoDesc & (SPD_LAUNCH | SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)) ? trans_it->srcTime : flit.start_time());
        }
        ss << (long)trans_it->srcTime << ' '
            /* <<a<<' ' */;
        for (auto& x : trans_it->sourceAddress) ss << x << ' ';
        for (auto& x : trans_it->destinationAddress) ss << x << ' ';
        ss << trans_it->protoDesc << ' ' << trans_it->packetSize << ' ' << trans_it->packetDelay.size() << ' ';
        for (auto& x : trans_it->packetDelay) ss << static_cast<long>(std::ceil(x - S_ELPS_)) << ' ';
        ss << endl;
        if (get_fd() != -1) {
            if (write(fd, ss.str().c_str(), ss.str().size()) != ss.str().size()) {
                perror("write");
            }
            std::cout << "[loong] dump delay info at time " << (long)a << std::endl;
        }
    }
}

void ProtoEngine::update_trans_normal(time_type a, ProtoStateMachine& trans) {
    switch (trans.status) {
        case ProtoStateMachine::DATA_TRANS:
            trans.status = ProtoStateMachine::INJECTED;
            break;
        case ProtoStateMachine::INJECTED:
            trans.status = ProtoStateMachine::DONE;
            break;
        default:
            // trans.status = ProtoStateMachine::IDLE;
            break;
    }
}

void ProtoEngine::update_trans_ack_at_receive_time(time_type a, ProtoStateMachine& trans) {
    if (trans.status == ProtoStateMachine::DATA_TRANS) {
        // Add new packet.
        SPacket packet;
        packet.startTime = (a > trans.dstTime) ? a : trans.dstTime;
        packet.sourceAddress = trans.destinationAddress;
        if (trans.protoDesc & (SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)) {
            for (int i = 0; i < packet.sourceAddress.size(); i++) {
                packet.sourceAddress[i] = 0;
            }
        }
        packet.destinationAddress = trans.sourceAddress;
        packet.packetSize = 1;
        packet.id = trans.id;
        std::cout << "ack_to_trans " << packet.startTime << std::endl;

        // Schedule exactly one addressed injection; the legacy helper made
        // an EVG with an empty source and also left a duplicate in inputTraces.
        sim_foundation::wsf().router(packet.sourceAddress).inputTrace(packet);
        mess_queue::wm_pointer().add_message(mess_event(packet.startTime, EVG_,
            packet.sourceAddress, packet.destinationAddress));

        trans.status = ProtoStateMachine::ACK_TRANS;
    } else {
        trans.status = ProtoStateMachine::DONE;
    }
}

bool ProtoEngine::parallelSafe() const {
    // ACK-producing callbacks can mutate a different router in this same tick.
    for (const auto &trans : trans_list_)
        if (trans.status != ProtoStateMachine::DONE &&
            (trans.protoDesc & (SPD_LAUNCH | SPD_BARRIER | SPD_LOCK | SPD_UNLOCK)))
            return false;
    return true;
}

int ProtoEngine::get_fd() {
    if (fd == -1) {
        fd = open(configuration::wap().delayinfo_fname().c_str(), O_WRONLY | O_CREAT, 0644);
        if (fd == -1) {
            perror("open");
        }
    }
    return fd;
}
