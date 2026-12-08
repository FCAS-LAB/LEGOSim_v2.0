SIMULATOR_ROOT ?= $(abspath ../..)
CXX ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -std=c++11
.PHONY: all clean
all: bin/phase_locality bin/segment bin/profile
bin/phase_locality: phase_locality.cpp $(SIMULATOR_ROOT)/interchiplet/includes/sync_protocol.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -I$(SIMULATOR_ROOT)/interchiplet/includes $< -o $@
clean:
	rm -rf bin

bin/segment: segment.cpp $(SIMULATOR_ROOT)/interchiplet/includes/sync_protocol.h
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -pthread -I$(SIMULATOR_ROOT)/interchiplet/includes $< -o $@
bin/profile: profile.cpp $(SIMULATOR_ROOT)/interchiplet/srcs/hier_sync_tree.cpp $(SIMULATOR_ROOT)/interchiplet/srcs/gm_runtime.cpp
	mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -pthread -I$(SIMULATOR_ROOT)/interchiplet/includes -I$(SIMULATOR_ROOT)/interchiplet/thirdparty/spdlog/include $^ -o $@
