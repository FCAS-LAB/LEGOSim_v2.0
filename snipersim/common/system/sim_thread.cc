#include "sim_thread.h"
#include "core_manager.h"
#include "log.h"
#include "simulator.h"
#include "core.h"
#include "sim_thread_manager.h"
#include "sim_api.h"

/// changed by loong at 2026-3-1
#include "performance_model.h"
#include "dvfs_manager.h"
SimThread::SimThread()
   : m_thread(NULL)
{
}

SimThread::~SimThread()
{
   delete m_thread;
}

void SimThread::run()
{
   core_id_t core_id = Sim()->getCoreManager()->registerSimThread(CoreManager::SIM_THREAD);

   // Set thread name for Sniper-in-Sniper simulations
   String threadName = String("sim-") + itostr(core_id);
   SimSetThreadName(threadName.c_str());

   LOG_PRINT("Sim thread starting...");

   Network *net = Sim()->getCoreManager()->getCoreFromID(core_id)->getNetwork();
   volatile bool cont = true;

   Sim()->getSimThreadManager()->simThreadStartCallback();

   // Turn off cont when we receive a quit message
   net->registerCallback(SIM_THREAD_TERMINATE_THREADS,
                         terminateFunc,
                         (void *)&cont);
   PerformanceModel *prfmdl = Sim()->getCoreManager()->getCurrentCore()->getPerformanceModel();
   const ComponentPeriod *dom_global = Sim()->getDvfsManager()->getGlobalDomain();
   UInt64 cycles;
   // Actual work gets done here
   while (cont){
       SubsecondTime start_time = prfmdl->getElapsedTime();
       // Convert SubsecondTime to cycles in global clock domain
       cycles = SubsecondTime::divideRounded(start_time, *dom_global);
       Sim()->getCoreManager()->reportCycles(core_id, cycles);
       net->netPullFromTransport();
   }
   SubsecondTime end_time = prfmdl->getElapsedTime();
   // Convert SubsecondTime to cycles in global clock domain
   cycles = SubsecondTime::divideRounded(end_time, *dom_global);
   Sim()->getCoreManager()->reportCycles(core_id, cycles);
   Sim()->getCoreManager()->exitSimThread(core_id);
   Sim()->getSimThreadManager()->simThreadExitCallback();

   LOG_PRINT("Sim thread exiting");
}

void SimThread::spawn()
{
   m_thread = _Thread::create(this);
   m_thread->run();
}

void SimThread::terminateFunc(void *vp, NetPacket pkt)
{
   bool *pcont = (bool*) vp;
   *pcont = false;
}
