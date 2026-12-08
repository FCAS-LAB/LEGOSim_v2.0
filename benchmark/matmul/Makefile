include ../common/build.mk

$(eval $(call cpu_target,matmul_c,matmul.cpp))
$(eval $(call gpu_target,matmul_cu,matmul.cu))

all: $(TARGETS)
