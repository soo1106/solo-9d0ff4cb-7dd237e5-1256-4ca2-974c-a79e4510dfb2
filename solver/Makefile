# Heat solver build targets
CXX ?= g++
CXXSTD := -std=c++17
WARN := -Wall -Wextra -Wpedantic -Wno-unused-parameter
OPT ?= -O2

SRCS := src/main.cpp src/heat.cpp
CORE := src/heat.cpp
TEST := tests/test_solver.cpp
BUILD := build

RELEASE_BIN := $(BUILD)/heat_solver
ASAN_BIN := $(BUILD)/heat_solver_asan
ASAN_TEST := $(BUILD)/heat_test_asan

ASAN_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

.PHONY: all release asan test selftest run-samples clean

all: release

$(BUILD):
	mkdir -p $(BUILD)

release: $(RELEASE_BIN)

$(RELEASE_BIN): $(SRCS) src/heat.hpp src/minijson.hpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(OPT) -o $@ $(SRCS)

asan: $(ASAN_BIN) $(ASAN_TEST)

$(ASAN_BIN): $(SRCS) src/heat.hpp src/minijson.hpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(ASAN_FLAGS) -o $@ $(SRCS)

$(ASAN_TEST): $(TEST) $(CORE) src/heat.hpp src/minijson.hpp | $(BUILD)
	$(CXX) $(CXXSTD) $(WARN) $(ASAN_FLAGS) -I src -o $@ $(TEST) $(CORE)

# Run the ASan/UBSan unit checks.
test: $(ASAN_TEST)
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 \
	  ./$(ASAN_TEST)

# Built-in CLI self test (release binary).
selftest: $(RELEASE_BIN)
	./$(RELEASE_BIN) --selftest

# Run both shipped sample configs through the ASan CLI (leak + UB coverage).
run-samples: $(ASAN_BIN)
	@echo '== pulse =='
	ASAN_OPTIONS=detect_leaks=1 ./$(ASAN_BIN) ../samples/pulse_config.json $(BUILD)/pulse_asan.json
	@echo '== sine =='
	ASAN_OPTIONS=detect_leaks=1 ./$(ASAN_BIN) ../samples/sine_config.json $(BUILD)/sine_asan.json
	@echo 'sample results written to $(BUILD)/'

clean:
	rm -rf $(BUILD)
