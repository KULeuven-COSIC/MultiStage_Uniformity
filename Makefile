# MultiStage masking generator
#
#   make                  build ./multistage
#   make test             build and check every built-in S-box (needs python3 and numpy);
#                         S-boxes with up to 6 input bits are also simulated if iverilog is installed
#   make library          regenerate sbox_library.h from its sources (needs internet access)
#   make clean

CXX      ?= g++
CXXFLAGS ?= -O2 -std=c++11 -Wall -Wextra
PYTHON   ?= python3

ifeq ($(OS),Windows_NT)
TARGET = multistage.exe
RM     = del /Q
else
TARGET = multistage
RM     = rm -f
endif

all: $(TARGET)

$(TARGET): multistage.cpp sbox_library.h
	$(CXX) $(CXXFLAGS) -o $@ multistage.cpp

test: $(TARGET)
	$(PYTHON) tools/check_library.py --generator ./$(TARGET) --sim 6

library:
	$(PYTHON) tools/make_library.py sbox_library.h

clean:
	$(RM) $(TARGET)

.PHONY: all test library clean
