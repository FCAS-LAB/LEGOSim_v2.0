include ../common/build.mk

$(eval $(call cpu_target,PageRank_c,PageRank.cpp))
$(eval $(call gpu_target,PageRank_cu,PageRank.cu))

all: $(TARGETS)
