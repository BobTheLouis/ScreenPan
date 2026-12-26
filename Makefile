CROSS ?= x86_64-w64-mingw32-
CXX   := $(shell command -v $(CROSS)g++-posix || echo $(CROSS)g++)
FLAGS := -std=c++17 -O2 -Wall -Wextra -municode -mwindows -static -s
LIBS  := -ld2d1 -ldwrite -ldwmapi -lole32 -luuid -lversion -lshell32 -ladvapi32 -lgdi32 -luser32 -lavrt
SRC   := src/main.cpp src/engine.cpp src/voice.cpp

ScreenPan.exe: $(SRC) src/engine.h src/voice.h src/pan.h src/spatial.h res/app.o
	$(CXX) $(FLAGS) $(EXTRA) $(SRC) $(EXTRA_SRC) res/app.o -o $@ $(LIBS)

res/app.o: res/app.rc res/app.manifest res/on.ico res/off.ico
	cd res && $(CROSS)windres app.rc -o app.o

installer: ScreenPan.exe
	makensis -V2 installer.nsi

test:
	g++ -std=c++17 -Wall tests/test_pan.cpp -o /tmp/test_pan && /tmp/test_pan

clean:
	rm -f ScreenPan.exe ScreenPan-Setup.exe res/app.o
.PHONY: installer test clean
