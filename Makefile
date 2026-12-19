PLUGIN_NAME = hypr-kinetic-scroll

CXXFLAGS ?= -O2
CXXFLAGS += -shared -fPIC -std=c++2b -g
LDFLAGS ?=

PKG_CONFIG = pkg-config --cflags pixman-1 libdrm hyprland pangocairo libinput libudev wayland-server xkbcommon

SRC = main.cpp kinetic.cpp
OUT = $(PLUGIN_NAME).so

all: $(OUT)

$(OUT): $(SRC) globals.hpp kinetic.hpp fling.hpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(SRC) -o $@ `$(PKG_CONFIG)`

check: fling_test.cpp fling.hpp
	mkdir -p build
	$(CXX) -std=c++23 -Wall -Wextra -Werror -UNDEBUG fling_test.cpp -o build/fling_test
	./build/fling_test

clean:
	rm -f $(OUT)
	rm -f build/fling_test

.PHONY: all check clean
