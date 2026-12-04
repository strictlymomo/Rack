RACK_DIR ?= $(abspath ../..)

SOURCES += $(wildcard src/*.cpp)
SOURCES += $(wildcard src/ui/*.cpp)

include $(RACK_DIR)/plugin.mk

# Dev Rack loads plugins from /tmp/Rack2/libRack.dylib. The link line records libRack.dylib.
ifdef ARCH_MAC
all: mac-load-path
mac-load-path: $(TARGET)
	install_name_tool -change libRack.dylib /tmp/Rack2/libRack.dylib $(TARGET) || true
	codesign -f -s - $(TARGET)
endif
