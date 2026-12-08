ENGINE := legosim
GPU_COUNT ?= 4
PROFILE ?= smoke
ENGINE ?= legosim_v2
ifeq ($(PROFILE),ae)
AE_LOAD ?= 1
BS_BUILD := build/ae/load-$(AE_LOAD)/gpus-$(GPU_COUNT)
else
BS_BUILD := build/$(PROFILE)/gpus-$(GPU_COUNT)
endif
OUT := $(BS_BUILD)/bin
GENERATED := $(BS_BUILD)/generated
CPPFLAGS += -I$(GENERATED)
RUN_ARGS := --gpu-count $(GPU_COUNT)
include ../common/build.mk

$(GENERATED):
	mkdir -p $@
$(GENERATED)/build_config.h: BS_topology.py Makefile | $(GENERATED)
	python3 BS_topology.py --gpu-count $(GPU_COUNT) --engine $(ENGINE) --header $@ --yaml $(GENERATED)/bench.yml --bin-dir '$(abspath $(OUT))'
$(GENERATED)/bench.yml: $(GENERATED)/build_config.h
	@test -f $@ || python3 BS_topology.py --gpu-count $(GPU_COUNT) --engine $(ENGINE) --header $< --yaml $@ --bin-dir '$(abspath $(OUT))'

$(eval $(call cpu_target,BS_c,BS.cpp))
$(eval $(call gpu_target,BS_cu,BS.cu))
$(TARGETS): $(GENERATED)/build_config.h
all: $(GENERATED)/bench.yml $(TARGETS)

.PHONY: run_two_round
run_two_round: all
	./run.sh --profile $(PROFILE) --gpu-count $(GPU_COUNT) --skip-build --rounds 2 --error 1
