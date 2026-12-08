SIMULATOR_ROOT ?= $(abspath ../..)
CXX ?= g++
.PHONY: all clean
all: bin/protocol
bin/protocol: protocol.cpp $(SIMULATOR_ROOT)/interchiplet/includes/sync_protocol.h $(SIMULATOR_ROOT)/interchiplet/includes/pipe_comm.h
	mkdir -p $(@D)
	$(CXX) -O2 -Wall -Wextra -std=c++11 -I$(SIMULATOR_ROOT)/interchiplet/includes $< -o $@
clean:
	rm -rf bin
