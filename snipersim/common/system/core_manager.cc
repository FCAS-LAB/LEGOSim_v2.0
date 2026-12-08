#include <sched.h>
#include <linux/unistd.h>
#include <sys/types.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <limits.h>
#include <algorithm>
#include <vector>

#include "core_manager.h"
#include "core.h"
#include "network.h"
#include "cache.h"
#include "config.h"

#include "log.h"

/// changed by loong at 2026-3-1
#include <algorithm>
#include "../../../interchiplet/includes/sync_protocol.h"

CoreManager::CoreManager()
      : m_core_tls(TLS::create())
      , m_thread_type_tls(TLS::create())
      , m_num_registered_sim_threads(0)
      , m_num_registered_core_threads(0)
      , m_num_sim_thread_exited(0)
      , m_slowest_core_id(0)
      , m_next_report_cycle(1)
{
   LOG_PRINT("Starting CoreManager Constructor.");

   for (UInt32 i = 0; i < Config::getSingleton()->getTotalCores(); i++)
   {
      m_cores.push_back(new Core(i));
      m_cycles.push_back(0);
   }

   LOG_PRINT("Finished CoreManager Constructor.");
}

CoreManager::~CoreManager()
{
   for (std::vector<Core *>::iterator i = m_cores.begin(); i != m_cores.end(); i++)
      delete *i;

   delete m_core_tls;
   delete m_thread_type_tls;
}

void CoreManager::initializeCommId(SInt32 comm_id)
{
   LOG_PRINT("initializeCommId - current core (id) = %p (%d)", getCurrentCore(), getCurrentCoreID());

   core_id_t core_id = getCurrentCoreID();

   LOG_ASSERT_ERROR(core_id != INVALID_CORE_ID, "Unexpected invalid core id : %d", core_id);

   LOG_PRINT("Initializing comm_id: %d to core_id: %d", comm_id, core_id);

   // Broadcast this update to other processes

   Config::getSingleton()->updateCommToCoreMap(comm_id, core_id);

   LOG_PRINT("Finished.");
}

void CoreManager::initializeThread(core_id_t core_id)
{
   m_core_tls->set(m_cores.at(core_id));
   m_thread_type_tls->setInt(APP_THREAD);

   LOG_PRINT("Initialize thread for core %p (%d)", m_cores.at(core_id), m_cores.at(core_id)->getId());
   LOG_ASSERT_ERROR(m_core_tls->get() == (void*)(m_cores.at(core_id)),
                    "TLS appears to be broken. %p != %p", m_core_tls->get(), (void*)(m_cores.at(core_id)));
}

void CoreManager::terminateThread()
{
   LOG_ASSERT_WARNING(m_core_tls->get() != NULL, "Thread not initialized while terminating.");
   m_core_tls->set(NULL);
}

Core *CoreManager::getCoreFromID(core_id_t id)
{
   LOG_ASSERT_ERROR(id < (core_id_t)Config::getSingleton()->getTotalCores(), "Illegal index in getCoreFromID!");
   return m_cores.at(id);
}

core_id_t CoreManager::registerSimThread(ThreadType type)
{
    if (getCurrentCore() != NULL)
    {
        LOG_PRINT_ERROR("registerSimMemThread - Initialized thread twice");
        return getCurrentCore()->getId();
    }

    ScopedLock sl(m_num_registered_threads_lock);

    UInt32 *num_registered_threads = NULL;
    if (type == SIM_THREAD)
       num_registered_threads = &m_num_registered_sim_threads;
    else if (type == CORE_THREAD)
       num_registered_threads = &m_num_registered_core_threads;
    else
       LOG_ASSERT_ERROR(false, "Unknown thread type %d", type);


    LOG_ASSERT_ERROR(*num_registered_threads < Config::getSingleton()->getTotalCores(),
                     "All sim threads already registered. %d > %d",
                     *num_registered_threads+1, Config::getSingleton()->getTotalCores());

    Core *core = m_cores.at(*num_registered_threads);

    m_core_tls->set(core);
    m_thread_type_tls->setInt(type);

    ++(*num_registered_threads);

    return core->getId();
}

bool CoreManager::amiSimThread()
{
    return m_thread_type_tls->getInt() == SIM_THREAD;
}

bool CoreManager::amiCoreThread()
{
    return m_thread_type_tls->getInt() == CORE_THREAD;
}

bool CoreManager::amiUserThread()
{
    return m_thread_type_tls->getInt() == APP_THREAD;
}

/// changed by loong at 2026-3-1
void CoreManager::reportCycles(core_id_t core_id, UInt64 cycles) {
    UInt64 *slot=&m_cycles.at(core_id);
    UInt64 previous=__atomic_load_n(slot,__ATOMIC_RELAXED);
    while (previous<cycles && !__atomic_compare_exchange_n(slot,&previous,cycles,false,
            __ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
    // Continue pulling local network packets while a syscall prepares or waits;
    // it must register its event before newer progress can be advertised.
    if (__atomic_load_n(&m_interchiplet_pending,__ATOMIC_SEQ_CST)) return;
    auto minimum=[&] {
        UInt64 value=~UInt64(0);
        for (const auto &cycle:m_cycles)
            value=std::min(value,__atomic_load_n(&cycle,__ATOMIC_RELAXED));
        return value;
    };
    if (minimum()<__atomic_load_n(&m_next_report_cycle,__ATOMIC_ACQUIRE)) return;
    ScopedLock rpc(m_interchiplet_lock);
    UInt64 current=minimum();
    if (!__atomic_load_n(&m_interchiplet_pending,__ATOMIC_SEQ_CST) &&
        current>=__atomic_load_n(&m_next_report_cycle,__ATOMIC_ACQUIRE))
        setNextReportCycles(InterChiplet::cycleSync(current).m_cycle_req);
}

void CoreManager::exitSimThread(core_id_t core_id) {
    ScopedLock rpc(m_interchiplet_lock);
    ++m_num_sim_thread_exited;
    if (m_num_sim_thread_exited == m_cores.size()){
        UInt64 latest=0;
        for (const auto &cycle:m_cycles)
            latest=std::max(latest,__atomic_load_n(&cycle,__ATOMIC_RELAXED));
        InterChiplet::cycleSync(latest);
    }
}