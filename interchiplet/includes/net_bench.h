#pragma once

#include <fstream>
#include <map>
#include <fcntl.h>
#include <unistd.h>
#include <sstream>

#include "global_define.h"

#define PAC_PAYLOAD_BIT 512
#define PAC_PAYLOAD_BYTE (PAC_PAYLOAD_BIT / 8)

/**
 * @defgroup net_bench
 * @brief Network benchmark interface.
 * @{
 */
/**
 * @brief Structure of one package in network.
 */
class NetworkBenchItem {
   public:
    /**
     * @brief Package injection cycle from the source side.
     */
    InterChiplet::InnerTimeType m_src_cycle;
    /**
     * @brief Package injection cycle from the destination side.
     */
    InterChiplet::InnerTimeType m_dst_cycle;
    /**
     * @brief Packate id. (Not used yet.)
     */
    uint64_t m_id;
    /**
     * @brief Source address.
     */
    InterChiplet::AddrType m_src;
    /**
     * @brief Destination address.
     */
    InterChiplet::AddrType m_dst;
    /**
     * @brief Size of package in bytes.
     */
    int m_pac_size;
    /**
     * @brief Synchronization protocol descriptor.
     */
    long m_desc;

   public:
    /**
     * @brief Construct Empty NetworkBenchItem.
     */
    NetworkBenchItem() : m_src_cycle(0), m_dst_cycle(0), m_id(0), m_pac_size(1), m_desc(0) {}

    /**
     * @brief Construct NetworkBenchItem from SyncCommand.
     * @param __src_cmd Structure of source command.
     * @param __dst_cmd Structure of destination command.
     */
    NetworkBenchItem(const InterChiplet::SyncCommand& __src_cmd,
                     const InterChiplet::SyncCommand& __dst_cmd)
        : m_src_cycle(__src_cmd.m_cycle1),
          m_dst_cycle(__dst_cmd.m_cycle1),
          m_id(0),
          m_dst(__src_cmd.m_dst),
          m_src(__src_cmd.m_src),
          m_pac_size(1),
          m_desc(__src_cmd.m_desc | __dst_cmd.m_desc) {
        // Calculate the number of flit.
        // One head flit is required any way.
        m_pac_size = __src_cmd.m_nbytes / PAC_PAYLOAD_BYTE +
                     ((__src_cmd.m_nbytes % PAC_PAYLOAD_BYTE) > 0 ? 1 : 0) + 1;
    }

    /**
     * @brief Construct NetworkBenchItem from SyncCommand.
     * @param __src_cmd Structure of source command.
     */
    NetworkBenchItem(const InterChiplet::SyncCommand& __src_cmd)
        : m_src_cycle(__src_cmd.m_cycle1),
          m_dst_cycle(0),
          m_id(0),
          m_dst(__src_cmd.m_dst),
          m_src(__src_cmd.m_src),
          m_pac_size(1),
          m_desc(__src_cmd.m_desc) {
        // Calculate the number of flit.
        // One head flit is required any way.
        m_pac_size = __src_cmd.m_nbytes / PAC_PAYLOAD_BYTE +
                     ((__src_cmd.m_nbytes % PAC_PAYLOAD_BYTE) > 0 ? 1 : 0) + 1;
    }

    /**
     * @brief Overloading operator <<.
     *
     * Write NetworkBenchItem to output stream.
     */
    friend std::ostream& operator<<(std::ostream& os, const NetworkBenchItem& __item) {
        os << __item.m_src_cycle << " " << __item.m_dst_cycle << " " << DIM_X(__item.m_src) << " "
           << DIM_Y(__item.m_src) << " " << DIM_X(__item.m_dst) << " " << DIM_Y(__item.m_dst) << " "
           << __item.m_pac_size << " " << __item.m_desc;
        return os;
    }

    /**
     * @brief Overloading operator >>.
     *
     * Read NetworkBenchItem from input stream.
     */
    friend std::istream& operator>>(std::istream& os, NetworkBenchItem& __item) {
        os >> __item.m_src_cycle >> __item.m_dst_cycle;
        long src_x, src_y, dst_x, dst_y;
        os >> src_x >> src_y >> dst_x >> dst_y;
        __item.m_src.push_back(src_x);
        __item.m_src.push_back(src_y);
        __item.m_dst.push_back(dst_x);
        __item.m_dst.push_back(dst_y);
        os >> __item.m_pac_size >> __item.m_desc;
        return os;
    }
};

/**
 * @brief List of network benchmark item.
 */
class NetworkBenchList : public std::multimap<InterChiplet::InnerTimeType, NetworkBenchItem> {
   public:
    /**
     * @brief Construct NetworkBenchList.
     */
    NetworkBenchList() : std::multimap<InterChiplet::InnerTimeType, NetworkBenchItem>(), fd(-1) {}

    /**
     * @brief Insert item into list.
     *
     * Take the start cycle on source side as ordering key.
     */
    void insert(const NetworkBenchItem& __item) {
        std::multimap<InterChiplet::InnerTimeType, NetworkBenchItem>::insert(
            std::pair<InterChiplet::InnerTimeType, NetworkBenchItem>(__item.m_src_cycle, __item));
    }

    /**
     * @brief Dump benchmark list to specified file.
     * @param __file_name Path to benchmark file.
     * @param __clock_rate Clock ratio (Simulator clock/Interchiplet clock).
     * @param __clamp_floor If >= 0, records with timestamps at or below this
     *        cycle are lifted to floor+1: the NoI's event queue asserts that
     *        no event starts before its current time, so a record committed
     *        after the NoI already passed its timestamp must be shifted
     *        (counted in __clamped as timing error).
     * @param __clamped Output: number of lifted records (may be NULL).
     */
    void dumpBench(const std::string& __file_name, double __clock_rate,
                   InterChiplet::InnerTimeType __clamp_floor = -1.0, long* __clamped = NULL) {
        if (fd < 0) {
            fd = open(__file_name.c_str(), O_WRONLY | O_CREAT, 0644);
            if (fd < 0) {
                perror("open");
                return;
            }
        }
        std::stringstream bench_of;
        // std::ofstream bench_of(__file_name, std::ios::out);
        for (auto& it : *this) {
            InterChiplet::InnerTimeType src_cycle = it.second.m_src_cycle;
            InterChiplet::InnerTimeType dst_cycle = it.second.m_dst_cycle;
            if (__clamp_floor >= 0 && src_cycle < __clamp_floor) {
                src_cycle = __clamp_floor + 1;
                if (__clamped) ++(*__clamped);
            }
            if (__clamp_floor >= 0 && dst_cycle > 0 && dst_cycle < __clamp_floor) {
                dst_cycle = __clamp_floor + 1;
            }
            bench_of << static_cast<InterChiplet::TimeType>(src_cycle * __clock_rate)
                     << " "
                     << static_cast<InterChiplet::TimeType>(dst_cycle * __clock_rate)
                     << " " << DIM_X(it.second.m_src) << " " << DIM_Y(it.second.m_src) << " "
                     << DIM_X(it.second.m_dst) << " " << DIM_Y(it.second.m_dst) << " "
                     << it.second.m_pac_size << " " << it.second.m_desc << std::endl;
        }
        if (write(fd, bench_of.str().c_str(), bench_of.str().size()) != bench_of.str().size()) {
            perror("write");
            return;
        }
    }

    /**
     * @brief Dump only the items accepted by __pred (hierarchical commit)
     * and remove them from the list.
     * @param __file_name Path to benchmark file.
     * @param __clock_rate Clock ratio (Simulator clock/Interchiplet clock).
     * @param __pred Commit predicate over NetworkBenchItem.
     * @param __hold_min Output: smallest source cycle among the items still
     *                   held back, or -1 when nothing is held. The NoI must
     *                   not advance past this cycle.
     * @param __clamp_floor Same semantics as in dumpBench().
     * @param __clamped Output: number of lifted records (may be NULL).
     * @return Number of items dumped.
     */
    template <typename Pred>
    std::size_t dumpBenchIf(const std::string& __file_name, double __clock_rate, Pred __pred,
                            InterChiplet::InnerTimeType* __hold_min,
                            InterChiplet::InnerTimeType __clamp_floor = -1.0,
                            long* __clamped = NULL) {
        if (__hold_min) *__hold_min = -1.0;
        if (empty()) return 0;
        if (fd < 0) {
            fd = open(__file_name.c_str(), O_WRONLY | O_CREAT, 0644);
            if (fd < 0) {
                perror("open");
                return 0;
            }
        }
        std::stringstream bench_of;
        std::size_t dump_cnt = 0;
        for (auto it = begin(); it != end();) {
            if (__pred(it->second)) {
                InterChiplet::InnerTimeType src_cycle = it->second.m_src_cycle;
                InterChiplet::InnerTimeType dst_cycle = it->second.m_dst_cycle;
                if (__clamp_floor >= 0 && src_cycle < __clamp_floor) {
                    src_cycle = __clamp_floor + 1;
                    if (__clamped) ++(*__clamped);
                }
                if (__clamp_floor >= 0 && dst_cycle > 0 && dst_cycle < __clamp_floor) {
                    dst_cycle = __clamp_floor + 1;
                }
                bench_of << static_cast<InterChiplet::TimeType>(src_cycle * __clock_rate)
                         << " "
                         << static_cast<InterChiplet::TimeType>(dst_cycle * __clock_rate)
                         << " " << DIM_X(it->second.m_src) << " " << DIM_Y(it->second.m_src)
                         << " " << DIM_X(it->second.m_dst) << " " << DIM_Y(it->second.m_dst)
                         << " " << it->second.m_pac_size << " " << it->second.m_desc
                         << std::endl;
                it = erase(it);
                dump_cnt++;
            } else {
                if (__hold_min && (*__hold_min < 0 || it->first < *__hold_min)) {
                    *__hold_min = it->first;
                }
                ++it;
            }
        }
        if (dump_cnt > 0 &&
            write(fd, bench_of.str().c_str(), bench_of.str().size()) !=
                static_cast<ssize_t>(bench_of.str().size())) {
            perror("write");
        }
        return dump_cnt;
    }

    ~NetworkBenchList() {
        if (fd != -1) {
            close(fd);
            // fd = -1;
        }
    }

   private:
    int fd;
    
};
/**
 * @}
 */
