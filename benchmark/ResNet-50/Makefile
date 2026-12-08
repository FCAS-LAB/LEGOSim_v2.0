include ../common/build.mk

$(eval $(call cpu_target,resnet_c,ResNet-50.cpp))
$(eval $(call cpu_target,cim,ResNet-50_CIM.cpp))
$(eval $(call gpu_target,resnet_cu,ResNet-50_block.cu ResNet-50.cu))

all: $(TARGETS)
