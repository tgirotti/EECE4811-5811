#CC := clang++-22
CXX := clang++-22
TIDY := clang-tidy-22

CXXFLAGS:= -O2 --std=c++26 -g -Wall -Wformat -Wformat=2 -Wconversion -Wimplicit-fallthrough \
-Werror=format-security \
-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 \
-D_GLIBCXX_ASSERTIONS \
-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST \
-fstrict-flex-arrays=3 \
-fstack-clash-protection -fstack-protector-strong \
-Wl,-z,nodlopen -Wl,-z,noexecstack \
-Wl,-z,relro -Wl,-z,now \
-Wl,--as-needed -Wl,--no-copy-dt-needed-entries

SRC := main.cpp
HEADERS := raid.hpp

TARGET := main
DEBUG_TARGET := main-debug
BENCHMARK_TARGET := benchmark

$(TARGET): $(SRC) $(HEADERS)
	$(CXX) $(CXXFLAGS) $(SRC) -o $(TARGET)

$(DEBUG_TARGET): $(SRC) $(HEADERS)
	$(CXX) $(DEBUGFLAGS) $(SRC) -o $(DEBUG_TARGET)


run: $(TARGET)
	./$(TARGET)

$(BENCHMARK_TARGET): performance_tests.cpp $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< -o $@ $(LDLIBS)

tidy:
	$(TIDY) $(SRC) performance_tests.cpp \
		--checks='*,-clang-analyzer-alpha.*,-llvmlibc*,-altera*,-google-runtime*,-misc-use-internal-linkage,-google-readability*,-readability-identifier*,-readability-braces*' \
		-- $(filter-out -Wl%,$(CXXFLAGS))

clean:
	rm -f $(TARGET) $(DEBUG_TARGET) $(BENCHMARK_TARGET)

.PHONY: run clean tidy
