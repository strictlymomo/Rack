RACK_DIR ?= $(abspath ../..)

include $(RACK_DIR)/arch.mk

SOURCES += $(wildcard src/*.cpp)
SOURCES += $(wildcard src/ui/*.cpp)

# PDFKit text extraction for SynthLibrary (Plan 5).
ifdef ARCH_MAC
SOURCES := $(filter-out src/PdfExtract.cpp,$(SOURCES))
SOURCES += src/PdfExtract.mm
LDFLAGS += -framework PDFKit -framework Foundation
endif

include $(RACK_DIR)/plugin.mk

# Dev Rack loads plugins from /tmp/Rack2/libRack.dylib. The link line records libRack.dylib.
ifdef ARCH_MAC
all: mac-load-path
mac-load-path: $(TARGET)
	install_name_tool -change libRack.dylib /tmp/Rack2/libRack.dylib $(TARGET) || true
	codesign -f -s - $(TARGET)
endif
