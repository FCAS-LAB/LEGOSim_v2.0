#include "sync_protocol.h"
#include <sys/wait.h>
#include <thread>
#include <cstdio>
#include <cstdlib>

int main() {
    pid_t children[2];
    for (int process=0;process<2;++process) {
        children[process]=fork();
        if (children[process]==0) {
            std::thread workers[2];
            for (int thread=0;thread<2;++thread) workers[thread]=std::thread([process,thread] {
                for (int i=0;i<500;++i) {
                    // Deliberately leave a diagnostic line unfinished.
                    std::printf("diagnostic-%d-",process);std::fflush(stdout);
                    auto cycle=1000000+process*10000+thread*1000+i;
                    auto reply=InterChiplet::cycleSync(cycle);
                    if (reply.m_cycle_resp!=static_cast<unsigned long>(cycle) ||
                        reply.m_cycle_req!=static_cast<unsigned long>(cycle+64)) std::abort();
                    std::printf("done\n");
                }
            });
            for (auto &thread:workers) thread.join();
            std::exit(0);
        }
    }
    for (auto child:children) {
        int status;waitpid(child,&status,0);
        if (!WIFEXITED(status) || WEXITSTATUS(status)) return 2;
    }
    puts("PASS_SYNC_TRANSPORT responses=2000");
    return 0;
}
