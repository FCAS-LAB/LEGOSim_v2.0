include ../common/build.mk
CPPFLAGS += -I$(SIMULATOR_ROOT)/snipersim/include

$(eval $(call cpu_target,DLRM,DLRM.cpp))
$(eval $(call gpu_target,dlrm_cu,DLRM.cu))

$(eval $(call cpu_target,dlrm_reference,DLRM.cpp))
$(OUT)/dlrm_reference: CPPFLAGS += -DAE_NATIVE_REFERENCE=1
all: $(TARGETS)
