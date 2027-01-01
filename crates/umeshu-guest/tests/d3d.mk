# Same checks against both production dispatchers and their private Unix ABI.
GUEST_TEST_DIR := ../umeshu-guest/tests
GUEST_FIXTURE := ../umeshu-dxvk/tests/guest_com_fixture.cpp
GUEST_HEADERS := $(GUEST_TEST_DIR)/d3d_test.hpp $(wildcard include/*.h unix/*.hpp ../umeshu-guest/include/*)
ifeq ($(shell uname -s),Darwin)
GUEST_EXPORTS := -Wl,-export_dynamic
GUEST_SHARED := -dynamiclib
else
GUEST_EXPORTS := -Wl,--export-dynamic
GUEST_SHARED := -shared
endif

$(OUT_DIR)/guest_com_fixture.so: $(GUEST_FIXTURE) $(wildcard ../umeshu-dxvk/include/*.h) ../umeshu-dxmt/unix/metal_wsi.hpp | $(OUT_DIR)
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -I../umeshu-dxvk/include -fPIC $(GUEST_SHARED) "$<" -o "$@"

$(OUT_DIR)/guest_nosym: $(GUEST_TEST_DIR)/d3d_nosym.cpp $(GUEST_HEADERS) $(GUEST_TEST_OBJECTS)
	$(CXX) $(COMMON_CXXFLAGS) $(GUEST_TEST_FLAGS) "$<" $(GUEST_TEST_OBJECTS) -lpthread -ldl -o "$@"

$(OUT_DIR)/guest_dispatch: $(GUEST_TEST_DIR)/d3d_dispatch.cpp $(GUEST_HEADERS) $(GUEST_TEST_OBJECTS)
	$(CXX) $(COMMON_CXXFLAGS) $(GUEST_TEST_FLAGS) $(GUEST_EXPORTS) "$<" $(GUEST_TEST_OBJECTS) -lpthread -ldl -o "$@"

.PHONY: guest-test
guest-test: $(OUT_DIR)/guest_nosym $(OUT_DIR)/guest_dispatch $(OUT_DIR)/guest_com_fixture.so
	"$(OUT_DIR)/guest_nosym"
	"$(OUT_DIR)/guest_dispatch" "$(abspath $(OUT_DIR)/guest_com_fixture.so)" window
	"$(OUT_DIR)/guest_dispatch" "$(abspath $(OUT_DIR)/guest_com_fixture.so)" relocated

host-test: guest-test
