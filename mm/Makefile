CXXFLAGS ?= -O2 -march=native
mm: main.cpp $(wildcard *.hpp) alpha.h
	g++ $(CXXFLAGS) -std=c++20 -Wall -Wextra -pthread $< -o $@ -lssl -lcrypto -lsecp256k1 -lsimdjson -lzstd -ldl
alphas/example.so: alphas/example.c alpha.h
	gcc -O2 -Wall -Wextra -shared -fPIC -I. $< -o $@ -lm
tests/unit: tests/unit.cpp $(wildcard *.hpp) alpha.h
	g++ $(CXXFLAGS) -std=c++20 -Wall -Wextra -O1 -fsanitize=address,undefined $< -o $@ -lsecp256k1 -lzstd -ldl
check: mm tests/unit alphas/example.so
	python3 -m pytest -q tests
.PHONY: check
