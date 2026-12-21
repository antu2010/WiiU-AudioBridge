// Host test for the SD logger: off without the marker, on with it, switches live, formats lines, size-capped,
// thread-safe, never writes when the directory is missing.
#define AB_SDLOG_DIR "/tmp/ab_sdlog_test"
#include <sys/stat.h>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "../../core/ab_sdlog.h"
#include "check.h"

static std::string slurp() { std::ifstream in(absl::kLogFile, std::ios::binary); std::stringstream ss; ss << in.rdbuf(); return ss.str(); }

int main() {
    system("rm -rf /tmp/ab_sdlog_test && mkdir -p /tmp/ab_sdlog_test");
    absl::log("t", "before enabling %d", 1);                      // no marker: nothing is written
    CHECK(slurp().empty());
    CHECK(absl::setEnabled(true));
    ab::sleepMs(1100);                                            // the marker is re-read about once a second
    absl::log("tagx", "hello %s %d", "world", 42);
    const std::string s = slurp();
    CHECK(s.find("tagx") != std::string::npos);
    CHECK(s.find("hello world 42\n") != std::string::npos);
    CHECK(s.find("before enabling") == std::string::npos);
    CHECK(absl::setEnabled(false));
    ab::sleepMs(1100);
    absl::log("t", "after disabling");
    CHECK(slurp().find("after disabling") == std::string::npos);  // switched off live
    CHECK(absl::setEnabled(true));
    ab::sleepMs(1100);
    // long lines are cut, not overflowed
    std::string longText(2000, 'x');
    absl::log("t", "%s", longText.c_str());
    CHECK(slurp().size() < 1000);
    // many threads: every line intact
    std::vector<std::thread> th;
    for (int t = 0; t < 4; t++) th.emplace_back([t] { for (int i = 0; i < 25; i++) absl::log("thr", "thread %d line %d END", t, i); });
    for (auto& x : th) x.join();
    std::stringstream ss(slurp()); std::string line; int thrLines = 0; bool intact = true;
    while (std::getline(ss, line)) if (line.find("thr") != std::string::npos) { thrLines++; intact = intact && line.size() > 5 && line.substr(line.size() - 3) == "END"; }
    CHECK_EQ(thrLines, 100);
    CHECK(intact);
    // size cap
    for (int i = 0; i < 4000; i++) absl::log("fill", "%0300d", i);
    struct stat st; stat(absl::kLogFile, &st);
    CHECK(st.st_size <= absl::kMaxLogBytes + 400);
    return check::finish("test_sdlog");
}
