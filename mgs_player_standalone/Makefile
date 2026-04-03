CXX = c++
CXXFLAGS = -std=c++17 -O2 -Wall -Wno-unused-function
LDFLAGS =

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    LDFLAGS += -framework CoreAudio -framework AudioToolbox -framework CoreFoundation
else ifeq ($(UNAME_S),Linux)
    LDFLAGS += -lpthread -lm -ldl
endif

TARGET = mgs_player
SRC = main.cpp

all: $(TARGET)

$(TARGET): $(SRC) font.h miniaudio.h
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
