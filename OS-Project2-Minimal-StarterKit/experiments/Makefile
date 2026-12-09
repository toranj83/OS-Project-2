CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -I../include
PROTO    := ../src/protocol.cpp
TIMEOUT  := timeout 15

all: exp1_fork_memory exp2_missing_eof exp3_big_reply_waitpid

exp1_fork_memory: exp1_fork_memory.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<
exp2_missing_eof: exp2_missing_eof.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<
exp3_big_reply_waitpid: exp3_big_reply_waitpid.cpp $(PROTO)
	$(CXX) $(CXXFLAGS) -o $@ $^

run: all
	$(TIMEOUT) ./exp1_fork_memory
	$(TIMEOUT) ./exp2_missing_eof
	$(TIMEOUT) ./exp3_big_reply_waitpid

clean:
	rm -f exp1_fork_memory exp2_missing_eof exp3_big_reply_waitpid
.PHONY: all run clean
