#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include <unistd.h>

#include "sync_protocol.h"

namespace {

struct Coord {
    int x;
    int y;
};

int envInt(const char* name, int fallback) {
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    return std::atoi(value);
}

int rankOf(int x, int y) { return x * 4 + y; }

Coord coordOf(int rank) { return Coord{rank / 4, rank % 4}; }

std::vector<int> groupForPhase(int phase, int rank) {
    int x = rank / 4;
    int y = rank % 4;

    if ((phase & 1) == 0) {
        // Quadrants: {(0,0),(0,1),(1,0),(1,1)}, ...
        int gx = (x / 2) * 2;
        int gy = (y / 2) * 2;
        return {rankOf(gx, gy), rankOf(gx, gy + 1),
                rankOf(gx + 1, gy), rankOf(gx + 1, gy + 1)};
    }

    // Rows: {(0,0),(0,1),(0,2),(0,3)}, ...
    return {rankOf(x, 0), rankOf(x, 1), rankOf(x, 2), rankOf(x, 3)};
}

struct PairOp {
    int writer;
    int reader;
};

PairOp pairFor(int phase, int round, int direction, int rank) {
    std::vector<int> group = groupForPhase(phase, rank);
    int pos = static_cast<int>(std::find(group.begin(), group.end(), rank) -
                               group.begin());

    static const int pairs[3][2][2] = {
        {{0, 1}, {2, 3}},
        {{0, 2}, {1, 3}},
        {{0, 3}, {1, 2}},
    };

    int pattern = round % 3;
    for (int i = 0; i < 2; ++i) {
        int a = pairs[pattern][i][0];
        int b = pairs[pattern][i][1];
        if (pos == a || pos == b) {
            PairOp op{group[a], group[b]};
            if (direction & 1) std::swap(op.writer, op.reader);
            return op;
        }
    }

    return PairOp{rank, rank};
}

InterChiplet::TimeType waitSync() {
    static std::string pending;
    while (pending.find('\n') == std::string::npos) {
        char buf[1024];
        ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) { std::cerr << "SYNC input closed" << std::endl; std::exit(2); }
        pending.append(buf, static_cast<std::size_t>(n));
    }

    std::size_t newline = pending.find('\n');
    std::string line = pending.substr(0, newline + 1);
    pending.erase(0, newline + 1);

    InterChiplet::SyncCommand cmd = InterChiplet::parseCmd(line);
    if (cmd.m_type != InterChiplet::SC_SYNC) {
        std::cerr << "Expected SYNC response, got " << InterChiplet::dumpCmd(cmd)
                  << std::endl;
        std::exit(EXIT_FAILURE);
    }
    return static_cast<InterChiplet::TimeType>(cmd.m_cycle1);
}

void issueWrite(InterChiplet::TimeType cycle, const Coord& src, const Coord& dst,
                int bytes) {
    InterChiplet::sendWriteCmd(cycle, src.x, src.y, dst.x, dst.y, bytes, 0);
    std::cout.flush();
}

void issueRead(InterChiplet::TimeType cycle, const Coord& writer,
               const Coord& reader, int bytes) {
    // READ is issued by the destination thread, but the protocol command uses
    // the same src/dst tuple as the WRITE record it consumes.
    InterChiplet::sendReadCmd(cycle, writer.x, writer.y, reader.x, reader.y,
                              bytes, 0);
    std::cout.flush();
}

void issueCycleAndWait(InterChiplet::TimeType cycle) {
    InterChiplet::sendCycleCmd(cycle);
    std::cout.flush();
    waitSync();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: phase_locality <x> <y>" << std::endl;
        return EXIT_FAILURE;
    }

    Coord self{std::atoi(argv[1]), std::atoi(argv[2])};
    int rank = rankOf(self.x, self.y);
    if (self.x < 0 || self.x >= 4 || self.y < 0 || self.y >= 4) {
        std::cerr << "coordinates must be in the 4x4 mesh" << std::endl;
        return EXIT_FAILURE;
    }

    // Pure-communication benchmark: no compute, only WRITE/READ traffic.
    // Two locality patterns alternate per application phase (even = 2x2
    // quadrants, odd = rows). Each phase reveals its intra-group connectivity
    // GRADUALLY: every round emits one perfect matching of the 4-node group
    // (round % 3), so three consecutive rounds are needed before the full K4
    // clique of a group is visible to the profiler. A short profile window
    // therefore samples an incomplete graph and the partitioner builds a tree
    // that does NOT match the current locality, inflating cross-domain traffic.
    const int phases = envInt("PHASE_LOCALITY_PHASES", 8);
    const int rounds_per_phase = envInt("PHASE_LOCALITY_ROUNDS", 40);
    const int app_phase_cycles = envInt("PHASE_LOCALITY_APP_PHASE_CYCLES", 400000);
    // Rounds are spread across the whole phase so locality is revealed over
    // time, not bursted at the phase start.
    const int round_spacing =
        envInt("PHASE_LOCALITY_ROUND_SPACING",
               rounds_per_phase > 0 ? app_phase_cycles / rounds_per_phase : 2500);
    const int bytes = envInt("PHASE_LOCALITY_BYTES", 4096);
    const int matching_rounds = envInt("PHASE_LOCALITY_MATCHING_ROUNDS", 1);
    if (phases<1 || rounds_per_phase<1 || app_phase_cycles<1 || round_spacing<1 || bytes<1 || matching_rounds<1) return 2;

    InterChiplet::TimeType local_cycle = 1 + rank;
    for (int phase = 0; phase < phases; ++phase) {
        InterChiplet::TimeType phase_base =
            static_cast<InterChiplet::TimeType>(phase) * app_phase_cycles;
        for (int round = 0; round < rounds_per_phase; ++round) {
            for (int direction = 0; direction < 2; ++direction) {
                PairOp op = pairFor(phase, round / matching_rounds, direction, rank);
                Coord writer = coordOf(op.writer);
                Coord reader = coordOf(op.reader);

                InterChiplet::TimeType planned =
                    phase_base + 100 +
                    static_cast<InterChiplet::TimeType>(round) * round_spacing +
                    static_cast<InterChiplet::TimeType>(direction) *
                        (round_spacing / 3) +
                    static_cast<InterChiplet::TimeType>(rank % 8);
                if (planned < local_cycle) planned = local_cycle;

                if (rank == op.writer) {
                    issueWrite(planned, writer, reader, bytes);
                } else {
                    issueRead(planned, writer, reader, bytes);
                }
                const auto completed = waitSync();
                local_cycle = std::max(planned, completed) + 1;
                issueCycleAndWait(local_cycle);
            }
        }

        InterChiplet::TimeType phase_end = phase_base + app_phase_cycles - 1;
        if (phase_end < local_cycle) phase_end = local_cycle;
        issueCycleAndWait(phase_end);
        local_cycle = phase_end + 1;
    }

    return EXIT_SUCCESS;
}
