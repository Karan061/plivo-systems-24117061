CXX = g++
CXXFLAGS = -O3 -Wall -Wextra -std=c++17

TARGETS = sender receiver

all: $(TARGETS)

sender: sender.cpp
	$(CXX) $(CXXFLAGS) sender.cpp -o sender

receiver: receiver.cpp
	$(CXX) $(CXXFLAGS) receiver.cpp -o receiver

clean:
	rm -f $(TARGETS)