CXX ?= c++
CXXFLAGS = -std=c++17 -O2 -Wall -Wno-unused-function
CXXFLAGS += $(shell sdl2-config --cflags)
LDFLAGS = $(shell sdl2-config --libs)

UNAME_S := $(shell uname -s 2>/dev/null || echo Windows)
ifeq ($(UNAME_S),Darwin)
    LDFLAGS += -framework CoreAudio -framework AudioToolbox -framework CoreFoundation
else ifneq (,$(findstring MINGW,$(UNAME_S)))
    LDFLAGS += -lmingw32 -lSDL2main -mwindows
    TARGET = mgs_player.exe
else ifeq ($(UNAME_S),Linux)
    LDFLAGS += -lpthread -lm -ldl
endif

TARGET ?= mgs_player
SRCS = main.cpp vox.cpp face.cpp disc.cpp codec.cpp sdl_state.cpp browser.cpp playback.cpp export.cpp radio.cpp fmv.cpp
OBJS = $(SRCS:.cpp=.o)
HDRS = vox.h face.h disc.h codec.h sdl_state.h playback.h export.h radio.h fmv.h

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(OBJS) $(LDFLAGS)

%.o: %.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJS)

.PHONY: all clean
