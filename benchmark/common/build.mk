# Shared build rules. Source setup_env.sh from the repository root first.
SIMULATOR_ROOT ?= $(abspath ../..)
PROFILE ?= smoke
ifeq ($(filter $(PROFILE),smoke legacy ae),)
$(error PROFILE must be smoke, legacy or ae)
endif
AE_LOAD ?= 1
ifeq ($(PROFILE),ae)
OUT ?= build/ae/load-$(AE_LOAD)/bin
CPPFLAGS += -DAE_LOAD=$(AE_LOAD) -include ../common/ae_profile.h
else
OUT ?= build/$(PROFILE)/bin
endif
CXX ?= g++
NVCC ?= nvcc
API_LIB := $(SIMULATOR_ROOT)/interchiplet/lib/libinterchiplet_c.a
CPPFLAGS += -I$(SIMULATOR_ROOT)/interchiplet/includes -I../common/thirdparty
ifeq ($(PROFILE),smoke)
CPPFLAGS += -DAE_SMOKE=1
endif
CXXFLAGS ?= -O2 -g -Wall -std=c++17
NVCCFLAGS ?= -O2 -g -std=c++14 --compiler-options=-Wall
API_HEADERS := $(wildcard $(SIMULATOR_ROOT)/interchiplet/includes/*.h)
LOCAL_HEADERS := $(wildcard *.h *.cuh) ../common/ae_profile.h ../common/ae_verify.h ../common/host_messages.cuh
TARGETS :=
.DEFAULT_GOAL := all
.PHONY: all clean clean_all run
$(OUT):
	mkdir -p $@
$(API_LIB):
	@echo 'Build the controller API first: ./install.sh' >&2
	@false

define cpu_target
TARGETS += $(OUT)/$(1)
$(OUT)/$(1): $(2) $(LOCAL_HEADERS) $(API_HEADERS) $(API_LIB) | $(OUT)
	$$(CXX) $$(CPPFLAGS) $$(CXXFLAGS) $(2) $$(API_LIB) -pthread -o $$@
endef

define gpu_target
TARGETS += $(OUT)/$(1)
$(OUT)/$(1): $(2) $(LOCAL_HEADERS) $(API_HEADERS) | $(OUT)
	$$(NVCC) $$(CPPFLAGS) $$(NVCCFLAGS) $(2) -L$$(SIMULATOR_ROOT)/gpgpu-sim/lib/$$(GPGPUSIM_CONFIG) --cudart shared -o $$@
endef
# Benchmark-specific target declarations follow this include.
clean:
	rm -rf build
clean_all: clean
run:
	./run.sh --profile $(PROFILE) $(RUN_ARGS)

VALIDATOR := ../common/build/validate
all: $(VALIDATOR)
$(VALIDATOR): ../common/validate.cpp
	mkdir -p $(@D)
	$(CXX) -O2 -std=c++11 $< -o $@
