include ../common/build.mk

$(eval $(call cpu_target,moe,MoE.cpp))
$(eval $(call cpu_target,dram,MoE_DRAM.cpp))
$(eval $(call gpu_target,moe_cu,MoE.cu))

all: $(TARGETS)
