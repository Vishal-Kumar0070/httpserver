CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -O2 -pthread -MMD -MP
LDFLAGS  = -pthread

SRC = $(wildcard src/*.cpp)
OBJ = $(SRC:src/%.cpp=build/%.o)

server: $(OBJ)
	$(CXX) $(OBJ) -o server $(LDFLAGS)

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	mkdir -p build

# Debug build with AddressSanitizer + UndefinedBehaviorSanitizer: catches memory bugs.
debug: CXXFLAGS = -std=c++17 -Wall -Wextra -Iinclude -O1 -g -pthread -fsanitize=address,undefined -fno-omit-frame-pointer
debug: LDFLAGS  = -pthread -fsanitize=address,undefined
debug:
	$(MAKE) clean
	$(MAKE) server CXXFLAGS="$(CXXFLAGS)" LDFLAGS="$(LDFLAGS)"
	mv server server-debug
	rm -rf build

build/unit_tests: tests/unit_tests.cpp build/HttpParser.o | build
	$(CXX) $(CXXFLAGS) tests/unit_tests.cpp build/HttpParser.o -o $@ $(LDFLAGS)

unit: build/unit_tests
	./build/unit_tests

# Unit tests, then the integration tests against all three server modes.
test: server unit
	bash tests/run_tests.sh

clean:
	rm -rf build server server-debug

-include $(OBJ:.o=.d)

.PHONY: unit test clean debug
