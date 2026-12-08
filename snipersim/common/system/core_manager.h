#ifndef CORE_MANAGER_H
#define CORE_MANAGER_H

#include "fixed_types.h"
#include "tls.h"
#include "lock.h"
#include "log.h"
#include "core.h"

#include <iostream>
#include <fstream>
#include <map>
#include <vector>

class Core;

class CoreManager
{
   public:
      CoreManager();
      ~CoreManager();

      enum ThreadType {
          INVALID,
          APP_THREAD,   // Application (Pin) thread
          CORE_THREAD,  // Core (Performance model) thread
          SIM_THREAD    // Simulator (Network model) thread
      };

      void initializeCommId(SInt32 comm_id);
      void initializeThread(core_id_t core_id);
      void terminateThread();
      core_id_t registerSimThread(ThreadType type);

      core_id_t getCurrentCoreID(int threadIndex = -1) // id of currently active core (or INVALID_CORE_ID)
      {
         Core *core = getCurrentCore(threadIndex);
         if (!core)
             return INVALID_CORE_ID;
         else
             return core->getId();
      }
      Core *getCurrentCore(int threadIndex = -1)
      {
          return m_core_tls->getPtr<Core>(threadIndex);
      }

      Core *getCoreFromID(core_id_t core_id);

      bool amiUserThread();
      bool amiCoreThread();
      bool amiSimThread();

      /// changed by loong at 2026-3-1
      class InterchipletCall {
         CoreManager& manager;
       public:
         explicit InterchipletCall(CoreManager& m):manager(m) {
            __atomic_add_fetch(&manager.m_interchiplet_pending,1,__ATOMIC_SEQ_CST);
         }
         ~InterchipletCall() {
            __atomic_sub_fetch(&manager.m_interchiplet_pending,1,__ATOMIC_SEQ_CST);
         }
      };
      Lock& interchipletLock() { return m_interchiplet_lock; }
      void reportCycles(core_id_t core_id, UInt64 cycles);
      void setNextReportCycles(UInt64 cycles) { __atomic_store_n(&m_next_report_cycle,cycles,__ATOMIC_RELEASE); }
      void exitSimThread(core_id_t core_id);
   private:

      UInt32 *tid_map;
      TLS *m_core_tls;
      TLS *m_thread_type_tls;

      UInt32 m_num_registered_sim_threads;
      UInt32 m_num_registered_core_threads;
      Lock m_num_registered_threads_lock;

      std::vector<Core*> m_cores;
      /// changed by loong at 2026-3-1
      std::vector<UInt64> m_cycles;
    //   std::vector<UInt8> m_sim_thread_exited;
      UInt32 m_num_sim_thread_exited;
      core_id_t m_slowest_core_id;
      UInt64 m_next_report_cycle;
      Lock m_interchiplet_lock;
      UInt32 m_interchiplet_pending = 0;
};

#endif
