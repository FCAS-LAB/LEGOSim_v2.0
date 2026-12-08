include ../common/build.mk

$(eval $(call cpu_target,mlp_c,MLP.cpp))
$(eval $(call cpu_target,dsa,MLP_DSA.cpp))
$(eval $(call gpu_target,mlp_cu,MLP.cu))

all: $(TARGETS)
