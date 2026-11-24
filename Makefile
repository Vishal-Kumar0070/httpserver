CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -Iinclude -O2
LDFLAGS  = -lpthread

SRC = $(wildcard src/*.cpp)
OBJ = $(SRC:src/%.cpp=build/%.o)

server: $(OBJ)
	$(CXX) $(OBJ) -o server $(LDFLAGS)

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	mkdir -p build

clean:
	rm -rf build server