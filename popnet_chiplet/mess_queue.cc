#include "mess_queue.h"
#include "sim_foundation.h"
#include <string>
#include <iostream>
#include <strstream>
#include <unistd.h>
#include <time.h>
#include <chrono>
#include <cstdlib>

#include "sync_protocol.h"

//#include"global.h"

//changed at 2020-5-23
ofstream logfile("popnet.log");

bool operator<(const mess_event & a, const mess_event & b) {
	return b > a;
}

bool operator>(const mess_event&a,const mess_event&b)
{
    if (a.event_start()!=b.event_start()) return a.event_start()>b.event_start();
    // In an exclusive-subnet experiment, unrelated queues must not choose a
    // different router/credit order at the same timestamp. Keep the legacy
    // ordering unless the experiment explicitly enables canonical phases.
    static const bool canonical = [] {
        const char *value=std::getenv("LEGOSIM_V2_NOI_CANONICAL_EVENTS");
        return value && std::atoi(value)!=0;
    }();
    if (!canonical) return false;
    auto phase=[](mess_type type) { return type==ROUTER_ ? 100 : static_cast<int>(type); };
    return phase(a.event_type())>phase(b.event_type());
}

mess_queue * mess_queue::m_pointer_ = nullptr;

mess_queue::mess_queue(time_type start_time):
    current_time_(0),
	last_time_(0),
	mess_counter_(0),
	m_q_(),
	total_finished_(0)
{
	current_time_ = start_time;
	m_pointer_ = this;
	//changed at 2020-5-8
	//add_message(mess_event(0, ROUTER_));
	//add_message(mess_event(TIME_0, ROUTER_));
}

string mess_queue:: mess_error_ = 
	string("This message type is not supported.\n");

//commented at 2020-3
//主循环，不断循环处理消息
void mess_queue::simulator() {
    using Clock = std::chrono::steady_clock;
    const auto execution_start = Clock::now();
	//changed at 2020-5-23
	//static uint64_t wireMsgCnt=0,creditMsgCnt=0;
	//time_type report_t = 0;
	time_type report_t=TIME_0;
	long total_incoming = 0;
	time_type sync_limit_time = TIME_0;
	bool updated;

	// 添加计时变量
	struct timespec last_sync_time, current_time;
	time_type total_sync_time = TIME_0;
	bool first_sync = true;

	setInitEvent();
	//修改此循环
	//when mess queue is not empty and simulation deadline has not reach
	while(m_q_.size() > 0 && (current_time_ <= (configuration
					::ap().sim_length()))) {
		/// changed by loong at 2026-2-27
		if (m_q_.top().event_start() >= (sync_limit_time - S_ELPS_) || sim_foundation::wsf().getStopFlag()) {
			// 记录当前时间（上一次sync返回后的时间）
			if (!first_sync) {
				clock_gettime(CLOCK_MONOTONIC, &current_time);
				double elapsed_time = (current_time.tv_sec - last_sync_time.tv_sec) * 1e9 + (current_time.tv_nsec - last_sync_time.tv_nsec);
				total_sync_time += elapsed_time;
				std::cout << "[loong] Time between sync calls: " << (long)elapsed_time << " ns" << std::endl;
			}

            const auto wait_start = Clock::now();
			InterChiplet::SyncCommandResult sync_res = InterChiplet::cycleSync(static_cast<InterChiplet::TimeType>(std::ceil(current_time_ - S_ELPS_)));

            sim_foundation::wsf().noteSyncWait(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-wait_start).count());

			// 记录sync返回后的时间
			clock_gettime(CLOCK_MONOTONIC, &last_sync_time);
			first_sync = false;

			sync_limit_time = sync_res.m_cycle_req == 0 ? configuration::ap().sim_length() : sync_res.m_cycle_req;
			sim_foundation::wsf().clearStopFlag();
			sim_foundation::wsf().init_file();
            sim_foundation::wsf().reload_domains();
			// if (current_time_ == TIME_0) sim_foundation::wsf().init_file();
			// else sim_foundation::wsf().readTraceFile();
			std::cout << "[loong] Sync at cycle " << (long)current_time_ << ", next sync limit time: " << sync_res.m_cycle_req << std::endl;
		}

        if (m_q_.top().event_start() >= sync_limit_time - S_ELPS_ &&
            sync_limit_time < configuration::ap().sim_length()) continue;

		//changed at 2021-10-26
		//mess_event current_message = * get_message();
		mess_event current_message=get_message();
		//changed at 2020-5-23
		//输出日志
		//logfile<<current_message;
		// if(current_message.event_type()==WIRE_||current_message.event_type()==CREDIT_){
		// 	logfile<<"\tFrom Router "<<current_message.src()
		// 		<<" to Router "<<current_message.des()
		// 		<<" Port "<<current_message.pc()
		// 		<<" Virtual Channel "<<current_message.vc()<<endl;
		// }
		remove_top_message();
		if (!(current_time_ <= ((current_message.event_start()) + S_ELPS_))) {
			std::cout << "current_time_: " << (long)current_time_ << " event_start(): " << (long)current_message.event_start() << std::endl;
		}
		//保证当前时间小于或等于事件开始时间
		Sassert(static_cast<bool>(current_time_ <= ((current_message.
					event_start()) + S_ELPS_)));
		//if(current_time_>current_message.event_start()+S_ELPS_)continue;
		current_time_ = current_message.event_start();
		// std::cout << "[loong] current_message type: " << current_message.event_type() << ", current time: " << (long)current_time_ << std::endl;

		//if(current_time_ > report_t) {
		//   cout<<"Current time: "<<current_time_<<" Incoming packets: "
		//	   <<total_incoming<<" Finished packets: "<<total_finished_<<endl;
		//	//changed at 2020-5-23
		//	//cout<<"Wire Message Count: "<<wireMsgCnt<<" Credit Message Count: "<<creditMsgCnt<<endl;
		//   sim_foundation::wsf().simulation_results();
		//   //changed at 2022-4-13
		//   //自定义报告周期
		//   //report_t += REPORT_PERIOD_;
		//   report_t+=configuration::ap().getReportPeriod();
		//}
		
		switch(current_message.event_type()) {

			case EVG_ ://读取轨迹文件的下一条记录
				//TODO: 改为读取外部输入
				sim_foundation::wsf().setTopIsEVG(false);
				sim_foundation::wsf().receive_EVG_message(current_message);
				total_incoming ++;
			break;

			case ROUTER_ :
				sim_foundation::wsf().receive_ROUTER_message(current_message);
			break;

			case WIRE_ :
				sim_foundation::wsf().receive_WIRE_message(current_message);
				//changed at 2020-5-23
				//wireMsgCnt++;
			break;

			case CREDIT_ :
				sim_foundation::wsf().receive_CREDIT_message(current_message);
				//changed at 2020-5-23
				//creditMsgCnt++;
			break;
			
			case RECONFIGURATION:
				sim_foundation::wsf().receive_RECONFIGURATION_message(current_message);
				break;

			default:
				throw pro_error(mess_error_);
			break;
		} 

		// TODO: Quick path
		// If there is no package in the network, directly jump to next EVG event.
		if (total_incoming == total_finished_ && !sim_foundation::wsf().getStopFlag())
		{
			// Copy events to temp event queue, except ROUTER event.
			std::vector<mess_event> temp_event_queue;
			std::vector<mess_event> temp_router_event_queue;
			double first_event_time = -1;
			double first_router_event_time = -1;
			while (m_q_.size() > 0)
			{
				if (m_q_.top().event_type() != ROUTER_)
				{
					if (first_event_time < 0)
					{
						first_event_time = m_q_.top().event_start();
					}
					temp_event_queue.push_back(m_q_.top());
				}
				else
				{
					if (first_router_event_time < 0)
					{
						first_router_event_time = m_q_.top().event_start();
					}
					temp_router_event_queue.push_back(m_q_.top());
				}
				m_q_.pop();
			}

			// If there are only ROUTER events in queue, quit simulation.
			if (first_event_time < 0)
			{
				break;
			}
			if (first_router_event_time < 0)
			{
				continue;
			}

			// Copy events back to message queue.
			while (temp_event_queue.size() > 0)
			{
				m_q_.push(temp_event_queue.front());
				temp_event_queue.erase(temp_event_queue.begin());
			}

			if (first_router_event_time < first_event_time)
			{
				// Add new ROUTER event.
				double t = (first_event_time - first_router_event_time) / PIPE_DELAY_;
				double new_router_event_time = first_router_event_time + floor(t) * PIPE_DELAY_;
                new_router_event_time = std::min(new_router_event_time, sync_limit_time);

				m_q_.push(mess_event(new_router_event_time, ROUTER_));
				current_time_ = new_router_event_time;
				std::cout << "Direct Forward to cycle: " << (long)current_time_ << " (" << t << ")" << std::endl;
			}
			else
			{
				// Copy router event back to event queue.
				while (temp_router_event_queue.size() > 0)
				{
					m_q_.push(temp_router_event_queue.front());
					temp_router_event_queue.erase(temp_router_event_queue.begin());
				}
			}
		}
	}

    sim_foundation::wsf().noteElapsed(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-execution_start).count());

	// 输出总的时间开销统计
	if (!first_sync) {
		std::cout << "[loong] Total time between InterChiplet::cycleSync calls: " << (long)total_sync_time << " ns" << std::endl;
		// std::cout << "[loong] Average time between sync calls: " << (total_sync_time / (first_sync ? 1 : (total_sync_time > 0 ? 1 : 1))) << " ns" << std::endl;
	}
}

void mess_queue::setInitEvent()
{
	switch(configuration::ap().routing_alg()){
	case RECONFIGURABLE_GRAPH_TOPO:
		add_message(mess_event(TIME_0-S_ELPS_/2,RECONFIGURATION));
	case GRAPH_TOPO:
		for(auto&p:routing_periods){
			add_message(mess_event(TIME_0,ROUTER_,p));
		}
		break;
	default:
		add_message(mess_event(TIME_0, ROUTER_));
	}
}

//changed at 2024-6-10
void mess_queue::update_EVG_cycle(time_type a)
{
	bool evg_found = false;
	std::vector<mess_event> temp_event_queue;

	while (m_q_.size() > 0)
	{
		temp_event_queue.push_back(m_q_.top());
		m_q_.pop();
	}

	// Copy events back to message queue.
	while (temp_event_queue.size() > 0)
	{
		mess_event x = temp_event_queue.front();
		if (x.event_type() == EVG_ && !evg_found) {
			if (x.event_start() > a) {
				std::cout << "update event start to " << a << std::endl;
				x.set_event_start(a);
			}
			evg_found = true;
		}
		temp_event_queue.erase(temp_event_queue.begin());
		m_q_.push(x);
	}

	if (!evg_found)
	{
		add_message(mess_event(a,EVG_));
	}
}

void mess_queue::reschedule_EVG_event(time_type new_time) {
    // 创建一个临时队列来保存所有非EVG事件
    std::vector<mess_event> temp_queue;

    // 遍历当前队列，移除所有EVG事件
    while (!m_q_.empty()) {
        mess_event event = m_q_.top();
        m_q_.pop();

        if (event.event_type() != EVG_) {
            temp_queue.push_back(event);
        }
    }

    // 将非EVG事件重新插入队列
    for (const auto& event : temp_queue) {
        m_q_.push(event);
    }

    // 插入新的EVG事件
    add_message(mess_event(new_time, EVG_));
}
