CXX := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -pedantic -O2 -Isrc

.PHONY: all clean

all: build/epub2md build/mdreader

build/epub2md: src/epub2md.cpp src/pugixml.cpp
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $^

build/mdreader: src/mdreader.cpp
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $^ -lncursesw

clean:
	rm -Rf build
