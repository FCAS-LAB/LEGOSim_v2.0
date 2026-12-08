#include "sim_foundation.h"
#include "mess_queue.h"
#include "SStd.h"
#include <string>
#include <ctime>
#include <unistd.h>
#include <iostream>
#include <sstream>
#include <cstring>
#include<algorithm>
#include <cstdlib>
#include <limits>
#include <stdexcept>

#include"changes/global.h"
#include"changes/router.h"

//***************************************************************************//
//***************************************************************************//
sim_foundation * sim_foundation::s_f_ = 0;
//void init_file(ifstream & inFile_);
//***************************************************************************//
sim_foundation::sim_foundation(): 
	inter_network_(),
	ary_size_(0),
	cube_size_(0),
	router_counter_(0),
	packet_counter_(0)/* ,
	inFile_() */,
	//changed at 2024-6-3
	proto_engine_(),
	/// changed by loong at 2026-2-27
	stop_flag_(false),
	top_is_evg_(false)

{
	s_f_ = this;
	ary_size_ = configuration::ap().ary_number();
	cube_size_ = configuration::ap().cube_number();
	long vc_size = configuration::ap().virtual_channel_number();
	long buff_size = configuration::ap().buffer_size();
	long outbuff_size = configuration::ap().outbuffer_size();
	long flit_size = configuration::ap().flit_size();

	// + 1 means, one for injection
	long phy_ports_t = cube_size_ * 2 + 1;
	//changed at 2020-5-20
	//权宜之计，这样做会增大不必要的内存消耗
	switch(configuration::ap().routing_alg()){
	case CHIPLET_STAR_TOPO_ROUTING:
		phy_ports_t=max(phy_ports_t,cube_size_*cube_size_)+1;
		break;
	case GRAPH_TOPO:
		CGraphTopo::init();
		break;
	case RECONFIGURABLE_GRAPH_TOPO:
		CReconfigTopoRouter::init_rtr();
		break;
	}
	/* if(configuration::ap().routing_alg()==CHIPLET_STAR_TOPO_ROUTING)
		phy_ports_t=max(phy_ports_t,cube_size_*cube_size_)+1; */
	router_counter_ = ary_size_;
	for(long i = 0; i < cube_size_ - 1; i++) {
		router_counter_ = router_counter_ * ary_size_;
	}
	add_type add_t;
	add_t.resize(cube_size_, 0);
	inter_network_.reserve(router_counter_);
	for(long i = 0; i < router_counter_; i++) {
		//changed at 2022-4-3
		/* inter_network_.push_back(sim_router_template
			(phy_ports_t, vc_size, buff_size, outbuff_size, add_t, 
			 ary_size_, flit_size));  */
		inter_network_.push_back(CRouter(phy_ports_t,vc_size,buff_size,outbuff_size,add_t,ary_size_,flit_size));
		//assign the address of the router
		add_t[cube_size_ - 1]++;
		for(long j = cube_size_ -1; j > 0; j--) {
			if(add_t[j] == ary_size_) {
				add_t[j] = 0;
				add_t[j-1]++;
			}
		}
		//changed at 2022-4-4
		switch(configuration::ap().routing_alg()){
		case XY_:
		case TXY_:
		case CHIPLET_ROUTING_MESH:
		case CHIPLET_STAR_TOPO_ROUTING:
			break;
		case GRAPH_TOPO:
			//CGraphTopo::init();
			break;
		case RECONFIGURABLE_GRAPH_TOPO:
			break;
		default:
			Sassert(false);
		}
	}
    const char *workers = std::getenv("LEGOSIM_V2_NOI_WORKERS");
    requested_workers_ = workers ? std::atoi(workers) : 0;
    if (requested_workers_ < 0 || requested_workers_ > 256)
        throw std::runtime_error("LEGOSIM_V2_NOI_WORKERS must be in [0,256]");
    const char *mapping = std::getenv("LEGOSIM_V2_NOI_PARTITION_FILE");
    if (mapping) partition_path_ = mapping;
    router_outputs_.resize(router_counter_);
    router_groups_.resize(1);
    active_router_mask_.assign(router_counter_,1);
    if(const char *rectangle=std::getenv("LEGOSIM_V2_NOI_ACTIVE_RECT")) {
        std::istringstream fields(rectangle);long x0,y0,x1,y1;std::string extra;
        if(!(fields>>x0>>y0>>x1>>y1) || fields>>extra || cube_size_!=2 ||
           configuration::ap().routing_alg()!=XY_ || requested_workers_!=1 ||
           x0<0 || y0<0 || x0>x1 || y0>y1 || x1>=ary_size_ || y1>=ary_size_)
            throw std::runtime_error("invalid static router rectangle (requires XY and one scheduler)");
        restricted_routers_=true;
        for(long id=0;id<router_counter_;++id)
            active_router_mask_[id]=id/ary_size_>=x0 && id/ary_size_<=x1 && id%ary_size_>=y0 && id%ary_size_<=y1;
    }
    for(long id=0;id<router_counter_;++id) if(active_router_mask_[id]) active_router_ids_.push_back(id);
    router_groups_[0]=active_router_ids_;
    if (requested_workers_ > 1 && cube_size_ == 2 && configuration::ap().routing_alg() == XY_)
        router_pool_.reset(new RouterPool(requested_workers_));
    reload_domains();
	// init_file();
}

inline void readAddress(add_type&add,ifstream&ifs,size_t dimension)
{
	long t;
	for(size_t i=0;i<dimension;i++){
		ifs>>t;
		Sassert(!ifs.eof());
		add.push_back(t);
	}
}
void readPacket(SPacket&packet,ifstream&ifs,size_t dimension)
{
	if(ifs>>packet.startTime){
		readAddress(packet.sourceAddress,ifs,dimension);
		readAddress(packet.destinationAddress,ifs,dimension);
		ifs>>packet.packetSize;
	}
}
//一下子把所有轨迹读入内存
// void sim_foundation::readTraceFile()
int sim_foundation::readTraceFile()
{
	// Sample trace file.
	if (!configuration::wap().sync_protocol_enable())
	{
		// ifstream traceFile(configuration::wap().trace_fname().c_str());
		SPacket packet;
		size_t cnt=0;
		//注入时间，源地址，目的地址，数据包大小
		while(traceFile>>packet.startTime){
			//readPacket(packet,traceFile,cube_size_);
			readAddress(packet.sourceAddress,traceFile,cube_size_);
			readAddress(packet.destinationAddress,traceFile,cube_size_);
			traceFile>>packet.packetSize;
			packet.id=cnt;
#ifdef FILTERING
			if(packet.startTime>=START_TIME){
#endif
			inputTrace(packet);
			router(packet.sourceAddress).inputTrace(packet);
			cnt++;
#ifdef FILTERING
			}
#endif
			packet.sourceAddress.clear();
			packet.destinationAddress.clear();
		}
		cout<<"Packet count: "<<cnt<<endl;
		return cnt;
	}
	// Synchronization protocol trace file.
	else
	{
		// ifstream traceFile(configuration::wap().trace_fname().c_str());
		ProtoPacket packet;
		size_t cnt = 0;
		static size_t packet_id = 0;
		traceFile.clear();
		while(traceFile >> packet.srcTime >> packet.dstTime)
		{
			//readPacket(packet,traceFile,cube_size_);
			readAddress(packet.sourceAddress,traceFile,cube_size_);
			readAddress(packet.destinationAddress,traceFile,cube_size_);
			traceFile >> packet.packetSize >> packet.protoDesc;
			packet.id=packet_id++;
#ifdef FILTERING
			if(packet.startTime>=START_TIME){
#endif
			// TODO
            check_active_address(packet.sourceAddress);
            check_active_address(packet.destinationAddress);
            if(restricted_routers_ && packet.protoDesc!=0)
                throw std::runtime_error("special protocol in a static network domain");
			SPacket spacket = proto_engine_.add_trans(packet);
			inputTrace(spacket);
			router(packet.sourceAddress).inputTrace(spacket);
			cnt++;
#ifdef FILTERING
			}
#endif
			// cout << "[loong] " << (long)packet.srcTime << " " << (long)packet.dstTime << " " << packet.packetSize << " " << packet.protoDesc << endl;
			packet.sourceAddress.clear();
			packet.destinationAddress.clear();
		}
		cout<<"Transaction count: "<<cnt<<endl;
		return cnt;
	}
}

//***************************************************************************//
//changed at 2021-10-26
void sim_foundation::init_file()
{
	if (!traceFile.is_open()) {
		traceFile.open(configuration::wap().trace_fname().c_str());
		if(!traceFile) {
			cerr<<"Can not open source file."<<endl;
			assert(0);
		}
	}

	int res = readTraceFile();

	// 如果读取到了新的trace，需要重新安排EVG事件
	// if (res > 0) {
	// 	// 找到所有trace中最小的startTime
	// 	time_type earliest_time = inputTraces.front().startTime;
	// 	for (const auto& trace : inputTraces) {
	// 		if (trace.startTime < earliest_time) {
	// 			earliest_time = trace.startTime;
	// 		}
	// 	}

	// 	// 如果之前已经有EVG事件，需要重新安排
	// 	if (top_is_evg_) {
	// 		// 调用重新安排EVG事件的方法
	// 		mess_queue::wm_pointer().reschedule_EVG_event(earliest_time);
	// 	} else {
	// 		// 首次读取的情况
	// 		mess_queue::wm_pointer().add_message(mess_event(earliest_time, EVG_));
	// 		top_is_evg_ = true;
	// 	}
	// }
	while(!inputTraces.empty()) {
        mess_queue::wm_pointer().add_message(mess_event(
                /* event_time_t */ inputTraces.front().startTime, EVG_,
                inputTraces.front().sourceAddress,
                inputTraces.front().destinationAddress));
        inputTraces.erase(inputTraces.begin());
	}
}
//***************************************************************************//
ostream& operator<<(ostream& os, const sim_foundation& sf)
{
	os <<"************Router list*************"<<endl;
	//changed at 2022-4-3
	/* vector<sim_router_template>::const_iterator first = (sf.inter_network_)
																	.begin();
	vector<sim_router_template>::const_iterator last = (sf.inter_network_)
																	  .end();
	for(; first != last; first++) {
		os<<(*first);
	} */
	for(auto&router:sf.inter_network_)os<<router;
	return os;
}

//***************************************************************************//

void sim_foundation::check_active_address(const add_type &address) const {
    if(!restricted_routers_)return;
    if(address.size()!=2 || address[0]<0 || address[1]<0 || address[0]>=ary_size_ || address[1]>=ary_size_ ||
       !active_router_mask_[address[0]*ary_size_+address[1]])
        throw std::runtime_error("router access escaped its static physical domain");
}

//karel: get the sim_router_template by add_type.
//changed at 2022-4-3
/*sim_router_template*/CRouter & sim_foundation::router(const add_type & a) 
{
    check_active_address(a);
	add_type::const_iterator first = a.begin();
	add_type::const_iterator last = a.end();
	long i = (* first); first++;
	for(; first!= last; first++) {
		i = i * ary_size_ + (*first);
	}
	return (inter_network_[i]);
}

//***************************************************************************//
//changed at 2022-4-3
const /*sim_router_template*/CRouter & sim_foundation::router(const 
			add_type & a) const 
{
    check_active_address(a);
	add_type::const_iterator first = a.begin();
	add_type::const_iterator last = a.end();
	long i = (* first); first ++;
	for(; first!= last; first++) {
		i = i * ary_size_ + (*first);
	}
	return (inter_network_[i]);
}

//***************************************************************************//
void sim_foundation::receive_EVG_message(mess_event mesg)
{
	//first, inject the flits 
    //add_type sor_addr_t;
	//changed at 2021-10-26
	//去掉无用的变量
    //add_type des_addr_t;
    //long pack_size_t;
	//sor_addr_t.reserve(cube_size_);
	//des_addr_t.reserve(cube_size_);
    /* for(long i = 0; i < cube_size_; i++) {
		long t; inFile_ >> t;
		Sassert(!inFile_.eof());
		sor_addr_t.push_back(t);
	}
    for(long i = 0; i < cube_size_; i++) {
		long t; inFile_ >> t;
		Sassert(!inFile_.eof());
		//des_addr_t.push_back(t);
	}
	inFile_ >> pack_size_t;
	Sassert(!inFile_.eof()); */
	// std::cout << "[loong] receive packet with source address: " << inputTraces.front().sourceAddress[0] << " " << inputTraces.front().sourceAddress[1] << ", packet id: " << inputTraces.front().id << std::endl;
	// router(/* sor_addr_t */inputTraces.front().sourceAddress).receive_packet();
	router(/* sor_addr_t */mesg.src()).receive_packet();
	packet_counter_++;

	//下一个外部数据包的时间
    /* if(!inFile_.eof()) {
        time_type event_time_t;
		inFile_ >> event_time_t;
		if(!inFile_.eof()) {
			mess_queue::wm_pointer().add_message(mess_event(
						event_time_t, EVG_));
		}
	} */
	// std::cout << "[loong] erase front trace with src_time: " << (long)inputTraces.begin()->startTime << std::endl;
	// inputTraces.erase(inputTraces.begin());
	// if(!inputTraces.empty()) {
	// 	mess_queue::wm_pointer().add_message(mess_event(inputTraces.front().startTime,EVG_));
	// 	top_is_evg_ = true;
	// 	// std::cout << "[loong] add new message with src_time: " << (long)inputTraces.front().startTime << std::endl;
	// }
}
//***************************************************************************//
//evaluate the address
bool sim_foundation::valid_address(const add_type & a) const {
	if(a.size() != cube_size_) {
		return false;
	}
	for(long i = 0; i < a.size(); i++) {
		if((a[i] >= ary_size_) || (a[i] < 0)) {
			return false;
		}
	}
	return true;
}

//***************************************************************************//
//router pipeline stage
void sim_foundation::receive_ROUTER_message(mess_event mesg)
{
	//changed at 2022-4-14
	/* mess_queue::wm_pointer().add_message(mess_event(
				mesg.event_start() + PIPE_DELAY_, ROUTER_)); */
	time_type p=mesg.getRoutingPeriod();
	mess_queue::wm_pointer().add_message(mess_event(mesg.event_start()+p,ROUTER_,p));

    advance_router_groups(p);
}

//***************************************************************************//
void sim_foundation::receive_WIRE_message(mess_event mesg)
{
	add_type des_t = mesg.des();
	long pc_t = mesg.pc();
	long vc_t = mesg.vc();
	flit_template & flits_t = mesg.get_flit();
	router(des_t).receive_flit(pc_t, vc_t, flits_t);
}

//***************************************************************************//
void sim_foundation::receive_CREDIT_message(mess_event mesg)
{
	add_type des_t = mesg.des();
	long pc_t = mesg.pc();
	long vc_t = mesg.vc();
	router(des_t).receive_credit(pc_t, vc_t);
}

//***************************************************************************//
void sim_foundation::simulation_results()
{
    dump_parallel_stats();
	//changed at 2022-4-3
	/* vector<sim_router_template>::const_iterator first = 
							inter_network_.begin();
	vector<sim_router_template>::const_iterator last = 
							inter_network_.end(); */
	double total_delay = 0;
	//calculate the total delay
	//changed at 2022-4-3
	/* first = inter_network_.begin();
	for(; first != last; first++) {
		total_delay += first->total_delay();
	} */
	for(auto&router:inter_network_)total_delay+=router.total_delay();
	long tot_f_t = mess_queue::wm_pointer().total_finished();

	double total_mem_power = 0;
	double total_crossbar_power = 0;
	double total_arbiter_power = 0;
	double total_power = 0;
	double total_link_power = 0;
	//changed at 2022-4-3
	/* vector<sim_router_template>::iterator ffirst = 
							inter_network_.begin();
	vector<sim_router_template>::iterator llast = 
							inter_network_.end();
	ffirst = inter_network_.begin();
	for(; ffirst != llast; ffirst++) {
		total_mem_power += ffirst->power_buffer_report();
		total_crossbar_power += ffirst->power_crossbar_report();
		total_arbiter_power += ffirst->power_arbiter_report();
		total_link_power += ffirst->power_link_report();
	} */
	for(auto&router:inter_network_){
		total_mem_power+=router.power_buffer_report();
		total_crossbar_power+=router.power_crossbar_report();
		total_arbiter_power+=router.power_arbiter_report();
		total_link_power+=router.power_link_report();
	}
	time_type curr_time = mess_queue::m_pointer().current_time();
	total_mem_power /= curr_time;
	total_crossbar_power /= curr_time;
	total_link_power /= curr_time;
	total_arbiter_power /= curr_time;
	total_power = total_mem_power + total_crossbar_power + total_arbiter_power +
		total_link_power;

	cout.precision(6);
	cout<<"**************************************************"<<endl;
	cout<<"total finished:       "<<tot_f_t<<endl;
	cout<<"average Delay:        "<< total_delay/tot_f_t<<endl;
	cout<<"total mem power:      "<<total_mem_power * POWER_NOM_<<endl;
	cout<<"total crossbar power: "<<total_crossbar_power * POWER_NOM_<<endl;
	cout<<"total arbiter power:  "<<total_arbiter_power * POWER_NOM_<<endl;
	cout<<"total link power:     "<<total_link_power * POWER_NOM_<<endl;
	cout<<"total power:          "<<total_power * POWER_NOM_<<endl;
	cout<<"**************************************************"<<endl;
}

//***************************************************************************//
//Check if the network is back to the inital state.
void sim_foundation::simulation_check()
{
	//changed at 2022-4-3
	/* vector<sim_router_template>::const_iterator first = 
					inter_network_.begin();
	vector<sim_router_template>::const_iterator last = 
					inter_network_.end();
	for(; first != last; first++) {
		first->empty_check();
	} */
	for(auto&router:inter_network_)router.empty_check();
	cout<<"simulation empty check is correct.\n";
}

//***************************************************************************//
string sim_foundation:: file_name_ =
 string("Invaid file name.\n");

//***************************************************************************//

void sim_foundation::receive_RECONFIGURATION_message(const mess_event&msg)
{
	time_type eventTime=msg.event_start(),nextReconfigTime=eventTime+CReconfigTopoRouter::getReconfigurationPeriod();
	CReconfigTopoRouter::reconfigurate(eventTime,nextReconfigTime);
	cout<<"Enter reconfiguration period "<<CReconfigTopoRouter::getCurrentReconfigurationPeriod()<<endl;
	mess_queue::wm_pointer().add_message(mess_event(nextReconfigTime,RECONFIGURATION));
}

void sim_foundation::inputTrace(const SPacket&packet)
{
	bool has_insert = false;
	for (std::size_t i = 0; i < inputTraces.size(); i ++) {
		if (inputTraces[i].startTime >= packet.startTime) {
			inputTraces.insert(inputTraces.begin() + i, packet);
			has_insert = true;
			break;
		}
	}
	if (!has_insert) {
		inputTraces.push_back(packet);
	}
}
