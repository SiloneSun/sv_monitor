# Independent SDK application. No dependency on hal_demo2, sv_hal or MI libraries.
EXEFILE := prog_monitor
APP_REL_PREFIX := bin
SV_MONITOR_ROOT := $(BUILD_TOP)/$(MODULE_PATH)
SUBDIRS := $(SV_MONITOR_ROOT)/src
INC := $(SV_MONITOR_ROOT)/third_party/spdlog/include $(SV_MONITOR_ROOT)/src $(INC)
LOCAL_CXXFLAGS += -std=c++17 -pthread -Os
LIBS += -pthread
