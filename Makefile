CXX ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror
PYTHON ?= python3

.PHONY: all test clean

all: build/gitlet

build:
	mkdir -p $@

build/gitlet: src/main.cpp $(wildcard src/*.hpp) | build
	$(CXX) $(CXXFLAGS) $< -o $@

test: build/gitlet
	$(PYTHON) tests/test_cli.py ./build/gitlet

clean:
	rm -rf build
