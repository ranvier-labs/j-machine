#include "image_io.hpp"
#include "mdp_golden.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace jmachine::golden;
namespace fs = std::filesystem;

constexpr std::uint32_t kResultAddr = 0x300u;
constexpr std::uint32_t kMdcArgErrAddr = 0x70du;

// Exact 32-bit unsigned mixing function used identically in both generated C
// code and the C++ reference oracle.
constexpr std::uint32_t mix32(std::uint32_t h, std::uint32_t v) {
  return h ^ (v + 0x9e3779b9u + (h << 6) + (h >> 2));
}

constexpr const char* kMix32C = R"C(
static unsigned int mix32(unsigned int h, unsigned int v) {
  return h ^ (v + 0x9e3779b9U + (h << 6) + (h >> 2));
}
)C";

std::string formatSignedLit(std::int32_t v) {
  if (v == std::numeric_limits<std::int32_t>::min()) {
    return "(-2147483647 - 1)";
  }
  if (v < 0) {
    return "(" + std::to_string(v) + ")";
  }
  return std::to_string(v);
}

std::string formatUnsignedLit(std::uint32_t v) {
  return std::to_string(v) + "U";
}

std::int32_t truncSignedBits(std::uint32_t v, unsigned width) {
  const std::uint32_t mask = (width == 32u) ? 0xffff'ffffu : ((1u << width) - 1u);
  const std::uint32_t m = v & mask;
  const std::uint32_t sign = 1u << (width - 1u);
  return static_cast<std::int32_t>((m ^ sign) - sign);
}

std::uint32_t truncUnsignedBits(std::uint32_t v, unsigned width) {
  const std::uint32_t mask = (width == 32u) ? 0xffff'ffffu : ((1u << width) - 1u);
  return v & mask;
}

fs::path findJmcBinary() {
  std::vector<fs::path> candidates;
  const char* srcDir = std::getenv("TEST_SRCDIR");
  const char* workspace = std::getenv("TEST_WORKSPACE");
  const char* runfilesDir = std::getenv("RUNFILES_DIR");

  if (srcDir && *srcDir) {
    if (workspace && *workspace) {
      candidates.push_back(fs::path(srcDir) / workspace / "compiler" / "jmc");
    }
    candidates.push_back(fs::path(srcDir) / "_main" / "compiler" / "jmc");
  }
  if (runfilesDir && *runfilesDir) {
    if (workspace && *workspace) {
      candidates.push_back(fs::path(runfilesDir) / workspace / "compiler" / "jmc");
    }
    candidates.push_back(fs::path(runfilesDir) / "_main" / "compiler" / "jmc");
  }
  candidates.push_back(fs::path("compiler") / "jmc");

  for (const fs::path& candidate : candidates) {
    std::error_code ec;
    if (fs::exists(candidate, ec) && !fs::is_directory(candidate, ec)) {
      return candidate;
    }
  }
  std::ostringstream msg;
  msg << "unable to locate //compiler:jmc in runfiles; tried:";
  for (const fs::path& candidate : candidates) {
    msg << "\n  - " << candidate.string();
  }
  throw std::runtime_error(msg.str());
}

fs::path makeScratchDir() {
  const char* tmpDir = std::getenv("TEST_TMPDIR");
  fs::path base = (tmpDir && *tmpDir)
                      ? fs::path(tmpDir)
                      : (fs::temp_directory_path()
                         / ("jmc_diff_" + std::to_string(getpid())));
  fs::create_directories(base);
  return base;
}

int runProcess(const fs::path& binary, const std::vector<std::string>& args,
               std::string& combinedOutput) {
  int pipefd[2];
  if (pipe(pipefd) != 0) {
    throw std::runtime_error("pipe() failed");
  }
  const pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    throw std::runtime_error("fork() failed");
  }
  if (pid == 0) {
    close(pipefd[0]);
    dup2(pipefd[1], STDOUT_FILENO);
    dup2(pipefd[1], STDERR_FILENO);
    close(pipefd[1]);

    std::vector<char*> argv;
    argv.reserve(args.size() + 2);
    std::string binStr = binary.string();
    argv.push_back(binStr.data());
    std::vector<std::string> owned = args;
    for (std::string& arg : owned) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    execv(binStr.c_str(), argv.data());
    _exit(127);
  }

  close(pipefd[1]);
  combinedOutput.clear();
  char buf[4096];
  for (;;) {
    const ssize_t n = read(pipefd[0], buf, sizeof(buf));
    if (n > 0) {
      combinedOutput.append(buf, static_cast<std::size_t>(n));
    } else if (n == 0) {
      break;
    } else if (errno != EINTR) {
      break;
    }
  }
  close(pipefd[0]);

  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      throw std::runtime_error("waitpid() failed");
    }
  }
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return -1;
}

struct MemoryCheck {
  std::size_t node = 0;
  std::uint32_t address = 0;
  Word expected = nil();
  std::string description;
};

class Harness {
 public:
  Harness() : jmc_(findJmcBinary()), scratch_(makeScratchDir()) {}

  void runCase(const std::string& name, const std::string& source,
               std::uint32_t expected, std::size_t nodes = 1,
               const std::vector<MemoryCheck>& extraChecks = {},
               std::uint64_t maxEvents = 500000) {
    const fs::path srcPath = scratch_ / (name + ".c");
    const fs::path imgPath = scratch_ / (name + ".image");
    {
      std::ofstream out(srcPath);
      if (!out) {
        throw std::runtime_error("cannot write " + srcPath.string());
      }
      out << source;
    }

    std::vector<std::string> args = {srcPath.string(), "-o", imgPath.string()};
    if (nodes > 1) {
      args.push_back("--nodes");
      args.push_back(std::to_string(nodes));
      args.push_back("--broadcast-image");
    }

    std::string compilerOutput;
    const int rc = runProcess(jmc_, args, compilerOutput);
    if (rc != 0) {
      std::cerr << "DIFFERENTIAL FAIL [" << name << "]: jmc exited with " << rc
                << "\n--- compiler output ---\n"
                << compilerOutput << "\n--- C source ---\n"
                << source << '\n';
      ++failedCount_;
      return;
    }

    Machine machine(nodes);
    machine.setTracingEnabled(false);
    jmachine::image_io::loadImage(
        imgPath.string(), nodes,
        [&](std::uint32_t addr, std::uint64_t val) {
          machine.writeCommonWord(addr, val);
        },
        [&](std::size_t node, std::uint32_t addr, std::uint64_t val) {
          machine.loaderWrite(node, addr, val);
        });

    auto allQuiescent = [&]() {
      for (std::size_t n = 0; n < nodes; ++n) {
        const NodeView v = machine.view(n);
        if (!v.background || v.queuePending[0] || v.queuePending[1]) {
          return false;
        }
      }
      return true;
    };

    bool completed = false;
    std::uint64_t executed = 0;
    constexpr std::uint64_t kBatch = 64;
    while (executed < maxEvents) {
      bool alive = true;
      for (std::uint64_t i = 0; i < kBatch && executed < maxEvents; ++i) {
        ++executed;
        if (!machine.step()) {
          alive = false;
          break;
        }
      }
      if (!alive) break;
      if (tag(machine.readMemory(0, kResultAddr)) == Tag::Int) {
        if (nodes == 1) {
          completed = true;
          break;
        }
        if (allQuiescent()) {
          // Allow a brief settle window so any queued one-way remote handlers
          // have definitely completed.
          bool settled = true;
          for (std::uint64_t s = 0; s < 512 && executed < maxEvents; ++s) {
            ++executed;
            if (!machine.step()) {
              settled = false;
              break;
            }
          }
          if (settled && allQuiescent()) {
            completed = true;
            break;
          }
        }
      }
    }

    for (std::size_t n = 0; n < nodes; ++n) {
      const NodeView v = machine.view(n);
      if (v.catastrophe) {
        std::cerr << "DIFFERENTIAL FAIL [" << name << "]: node " << n
                  << " entered catastrophe (lastFault=0x" << std::hex
                  << unsigned(v.lastFault) << " ip=0x" << v.ip << std::dec
                  << ")\n--- C source ---\n"
                  << source << '\n';
        ++failedCount_;
        return;
      }
      if (nodes > 1 && machine.readMemory(n, kMdcArgErrAddr) != integer(0)) {
        std::cerr << "DIFFERENTIAL FAIL [" << name << "]: node " << n
                  << " reported MDC argument error 0x" << std::hex
                  << machine.readMemory(n, kMdcArgErrAddr) << std::dec
                  << "\n--- C source ---\n"
                  << source << '\n';
        ++failedCount_;
        return;
      }
    }

    const Word resultWord = machine.readMemory(0, kResultAddr);
    if (!completed || tag(resultWord) != Tag::Int) {
      std::cerr << "DIFFERENTIAL FAIL [" << name << "]: did not complete within "
                << maxEvents << " events (resultWord=0x" << std::hex
                << resultWord << std::dec << ")\n--- C source ---\n"
                << source << '\n';
      ++failedCount_;
      return;
    }

    const std::uint32_t actual = data(resultWord);
    if (actual != expected) {
      std::cerr << "DIFFERENTIAL MISMATCH [" << name << "]: expected=0x"
                << std::hex << std::setw(8) << std::setfill('0') << expected
                << " (" << std::dec << static_cast<std::int32_t>(expected)
                << ") actual=0x" << std::hex << std::setw(8)
                << std::setfill('0') << actual << " (" << std::dec
                << static_cast<std::int32_t>(actual) << ")\n--- C source ---\n"
                << source << '\n';
      ++failedCount_;
      return;
    }

    for (const MemoryCheck& check : extraChecks) {
      const Word got = machine.readMemory(check.node, check.address);
      if (got != check.expected) {
        std::cerr << "DIFFERENTIAL MEMORY CHECK FAIL [" << name << "] ("
                  << check.description << ") node=" << check.node << " addr=0x"
                  << std::hex << check.address << " expected=0x"
                  << check.expected << " actual=0x" << got << std::dec
                  << "\n--- C source ---\n"
                  << source << '\n';
        ++failedCount_;
        return;
      }
    }

    ++passedCount_;
    totalEvents_ += executed;
  }

  std::size_t passedCount() const { return passedCount_; }
  std::size_t failedCount() const { return failedCount_; }
  std::uint64_t totalEvents() const { return totalEvents_; }

 private:
  fs::path jmc_;
  fs::path scratch_;
  std::size_t passedCount_ = 0;
  std::size_t failedCount_ = 0;
  std::uint64_t totalEvents_ = 0;
};

// ---------------------------------------------------------------------------
// Part A: Directed Differential Battery (exact C++ reference oracles)
// ---------------------------------------------------------------------------

void runDirectedTests(Harness& harness) {
  // 1. Signed and unsigned 32-bit arithmetic, comparisons, and promotions.
  {
    const std::string src = std::string(kMix32C) + R"C(
int main(void) {
  unsigned int h = 0x12345678U;
  int a = -123456;
  int b = 789;
  int c = -17;
  unsigned int u1 = 0xffffffffU;
  unsigned int u2 = 0x80000001U;
  unsigned int u3 = 37U;

  h = mix32(h, (unsigned int)(a + b));
  h = mix32(h, (unsigned int)(a - b));
  h = mix32(h, (unsigned int)(b * c));
  h = mix32(h, (unsigned int)(a / b));
  h = mix32(h, (unsigned int)(a % b));
  h = mix32(h, (unsigned int)((-a) / c));
  h = mix32(h, (unsigned int)((-a) % c));
  h = mix32(h, (unsigned int)(+c));
  h = mix32(h, (unsigned int)(-c));

  h = mix32(h, u1 + 5U);
  h = mix32(h, 0U - 1U);
  h = mix32(h, -u2);
  h = mix32(h, u2 * 3U);
  h = mix32(h, u1 / u3);
  h = mix32(h, u1 % u3);
  h = mix32(h, u2 / 17U);
  h = mix32(h, u2 % 17U);

  h = mix32(h, (unsigned int)((-1 < 1U) ? 10 : 20));
  h = mix32(h, (unsigned int)((u2 > 0x7fffffffU) ? 1 : 0));
  h = mix32(h, (unsigned int)((a < b) + (b > c) * 2 + (a <= a) * 4 + (c >= b) * 8));

  short sh = -33;
  unsigned short ush = 100U;
  signed char sc = -9;
  _Bool bo = 42;
  h = mix32(h, (unsigned int)(sh + sc + (int)bo));
  h = mix32(h, (unsigned int)(ush - 200U));
  return (int)h;
}
)C";

    std::uint32_t h = 0x12345678u;
    const std::int32_t a = -123456;
    const std::int32_t b = 789;
    const std::int32_t c = -17;
    const std::uint32_t u1 = 0xffffffffu;
    const std::uint32_t u2 = 0x80000001u;
    const std::uint32_t u3 = 37u;
    h = mix32(h, static_cast<std::uint32_t>(a + b));
    h = mix32(h, static_cast<std::uint32_t>(a - b));
    h = mix32(h, static_cast<std::uint32_t>(b * c));
    h = mix32(h, static_cast<std::uint32_t>(a / b));
    h = mix32(h, static_cast<std::uint32_t>(a % b));
    h = mix32(h, static_cast<std::uint32_t>((-a) / c));
    h = mix32(h, static_cast<std::uint32_t>((-a) % c));
    h = mix32(h, static_cast<std::uint32_t>(+c));
    h = mix32(h, static_cast<std::uint32_t>(-c));
    h = mix32(h, u1 + 5u);
    h = mix32(h, 0u - 1u);
    h = mix32(h, 0u - u2);
    h = mix32(h, u2 * 3u);
    h = mix32(h, u1 / u3);
    h = mix32(h, u1 % u3);
    h = mix32(h, u2 / 17u);
    h = mix32(h, u2 % 17u);
    h = mix32(h, (static_cast<std::uint32_t>(-1) < 1u) ? 10u : 20u);
    h = mix32(h, (u2 > 0x7fffffffu) ? 1u : 0u);
    h = mix32(h, static_cast<std::uint32_t>((a < b) + (b > c) * 2
                                            + 4 + (c >= b) * 8));
    // Word-addressed J-Machine C: short/unsigned short are 32-bit words.
    const std::int32_t sh = -33;
    const std::uint32_t ush = 100u;
    const std::int32_t sc = -9;
    const std::int32_t bo = 1;
    h = mix32(h, static_cast<std::uint32_t>(sh + sc + bo));
    h = mix32(h, ush - 200u);
    harness.runCase("directed_signed_unsigned_arith", src, h);
  }

  // 2. Signed and unsigned shifts across edge shift counts (0..31).
  {
    const std::string src = std::string(kMix32C) + R"C(
int main(void) {
  unsigned int h = 0x2468ace0U;
  unsigned int uv[4] = {0x80000001U, 0xffffffffU, 0x12345678U, 0x5a5a5a5aU};
  int sv[4] = {-1, -1024, -1073741825, 13579};
  int counts[7] = {0, 1, 3, 7, 15, 24, 31};
  int i, j;
  for (i = 0; i < 4; i++) {
    for (j = 0; j < 7; j++) {
      int k = counts[j];
      h = mix32(h, uv[i] << k);
      h = mix32(h, uv[i] >> k);
      h = mix32(h, (unsigned int)(sv[i] >> k));
    }
  }
  int pos = 19;
  for (j = 0; j < 5; j++) {
    int k = counts[j];
    h = mix32(h, (unsigned int)(pos << k));
  }
  unsigned int cu = 0x89abcdefU;
  cu >>= 5;
  cu <<= 3;
  int cs = -4096;
  cs >>= 4;
  h = mix32(h, cu);
  h = mix32(h, (unsigned int)cs);
  return (int)h;
}
)C";

    std::uint32_t h = 0x2468ace0u;
    const std::array<std::uint32_t, 4> uv = {
        0x80000001u, 0xffffffffu, 0x12345678u, 0x5a5a5a5au};
    const std::array<std::int32_t, 4> sv = {-1, -1024, -1073741825, 13579};
    const std::array<int, 7> counts = {0, 1, 3, 7, 15, 24, 31};
    for (int i = 0; i < 4; ++i) {
      for (int k : counts) {
        h = mix32(h, uv[i] << k);
        h = mix32(h, uv[i] >> k);
        h = mix32(h, static_cast<std::uint32_t>(sv[i] >> k));
      }
    }
    const std::int32_t pos = 19;
    for (int j = 0; j < 5; ++j) {
      h = mix32(h, static_cast<std::uint32_t>(pos << counts[j]));
    }
    std::uint32_t cu = 0x89abcdefu;
    cu >>= 5;
    cu <<= 3;
    std::int32_t cs = -4096;
    cs >>= 4;
    h = mix32(h, cu);
    h = mix32(h, static_cast<std::uint32_t>(cs));
    harness.runCase("directed_shifts", src, h);
  }

  // 3. Remainder (%) by powers of 2 >= 64 (unsigned, compound %=, and signed).
  {
    const std::string src = std::string(kMix32C) + R"C(
int main(void) {
  unsigned int h = 0x13579bdfU;
  unsigned int vals[7] = {0U, 63U, 64U, 65U, 1000U, 0x12345678U, 0xffffffffU};
  int i;
  for (i = 0; i < 7; i++) {
    unsigned int x = vals[i];
    h = mix32(h, x % 64U);
    h = mix32(h, x % 128U);
    h = mix32(h, x % 256U);
    h = mix32(h, x % 512U);
    h = mix32(h, x % 1024U);
    h = mix32(h, x % 2048U);
    h = mix32(h, x % 4096U);
    h = mix32(h, x % 65536U);
    h = mix32(h, x % 0x80000000U);
  }
  unsigned int a = 0xdeadbeefU;
  a %= 4096U;
  h = mix32(h, a);
  a %= 512U;
  h = mix32(h, a);
  a %= 64U;
  h = mix32(h, a);

  int svals[6] = {-1, -63, -64, -65, -1000, 99999};
  for (i = 0; i < 6; i++) {
    int s = svals[i];
    h = mix32(h, (unsigned int)(s % 64));
    h = mix32(h, (unsigned int)(s % 128));
    h = mix32(h, (unsigned int)(s % 512));
    h = mix32(h, (unsigned int)(s % 1024));
  }
  return (int)h;
}
)C";

    std::uint32_t h = 0x13579bdfu;
    const std::array<std::uint32_t, 7> vals = {
        0u, 63u, 64u, 65u, 1000u, 0x12345678u, 0xffffffffu};
    for (std::uint32_t x : vals) {
      for (std::uint32_t d :
           {64u, 128u, 256u, 512u, 1024u, 2048u, 4096u, 65536u, 0x80000000u}) {
        h = mix32(h, x % d);
      }
    }
    std::uint32_t a = 0xdeadbeefu;
    a %= 4096u;
    h = mix32(h, a);
    a %= 512u;
    h = mix32(h, a);
    a %= 64u;
    h = mix32(h, a);
    for (std::int32_t s : {-1, -63, -64, -65, -1000, 99999}) {
      for (std::int32_t d : {64, 128, 512, 1024}) {
        h = mix32(h, static_cast<std::uint32_t>(s % d));
      }
    }
    harness.runCase("directed_mod_powers_of_two", src, h);
  }

  // 4. Unsigned ++/-- crossing 0xffffffffU <-> 0U and 0x7fffffffU <-> 0x80000000U.
  {
    const std::string src = std::string(kMix32C) + R"C(
struct Box { unsigned int u; };
unsigned int g_u = 0xffffffffU;

int main(void) {
  unsigned int h = 0xabcdef01U;
  unsigned int u = 0xffffffffU;
  unsigned int a = u++;
  unsigned int b = ++u;
  unsigned int c = u--;
  unsigned int d = --u;
  unsigned int e = --u;
  h = mix32(h, a);
  h = mix32(h, b);
  h = mix32(h, c);
  h = mix32(h, d);
  h = mix32(h, e);
  h = mix32(h, u);

  unsigned int mid = 0x7fffffffU;
  h = mix32(h, mid++);
  h = mix32(h, mid);
  h = mix32(h, ++mid);
  h = mix32(h, mid--);
  h = mix32(h, --mid);

  h = mix32(h, g_u++);
  h = mix32(h, --g_u);

  unsigned int arr[2] = {0x7fffffffU, 0U};
  unsigned int *p = arr;
  h = mix32(h, (*p)++);
  h = mix32(h, *p);
  h = mix32(h, --arr[1]);
  h = mix32(h, arr[1]++);

  struct Box box = {0xffffffffU};
  h = mix32(h, ++box.u);
  h = mix32(h, box.u--);
  h = mix32(h, box.u);
  return (int)h;
}
)C";

    std::uint32_t h = 0xabcdef01u;
    std::uint32_t u = 0xffffffffu;
    const std::uint32_t a = u++;
    const std::uint32_t b = ++u;
    const std::uint32_t c = u--;
    const std::uint32_t d = --u;
    const std::uint32_t e = --u;
    for (std::uint32_t v : {a, b, c, d, e, u}) h = mix32(h, v);

    std::uint32_t mid = 0x7fffffffu;
    h = mix32(h, mid++);
    h = mix32(h, mid);
    h = mix32(h, ++mid);
    h = mix32(h, mid--);
    h = mix32(h, --mid);

    std::uint32_t g_u = 0xffffffffu;
    h = mix32(h, g_u++);
    h = mix32(h, --g_u);

    std::uint32_t arr[2] = {0x7fffffffu, 0u};
    h = mix32(h, arr[0]++);
    h = mix32(h, arr[0]);
    h = mix32(h, --arr[1]);
    h = mix32(h, arr[1]++);

    std::uint32_t box_u = 0xffffffffu;
    h = mix32(h, ++box_u);
    h = mix32(h, box_u--);
    h = mix32(h, box_u);
    harness.runCase("directed_unsigned_inc_dec", src, h);
  }

  // 5. Ternary ?: and short-circuit && / || with side-effect verification.
  {
    const std::string src = std::string(kMix32C) + R"C(
int side_mask = 0;

int touch(int bit, int ret) {
  side_mask |= bit;
  return ret;
}

int main(void) {
  unsigned int h = 0x31415926U;
  int r1 = 0 && touch(1, 1);
  int r2 = 1 || touch(2, 0);
  int r3 = 1 && touch(4, 9);
  int r4 = 0 || touch(8, 7);
  int r5 = (touch(16, 0) && touch(32, 1)) || touch(64, 5);
  int r6 = 0 ? touch(128, 11) : touch(256, 22);
  int r7 = 1 ? touch(512, 33) : touch(1024, 44);
  int r8 = 0 ? 1 : (1 ? (0 ? 2 : 3) : 4);
  unsigned int r9 = (1 ? -1 : 1U);
  int x = 10, y = 20;
  int *p = (r3 ? &x : &y);
  *p += 5;
  int buf[4] = {10, 20, 30, 40};
  int *bp = buf + 2;
  int r10 = (1 || bp[-1]);
  int r11 = (0 && bp[-1]);

  h = mix32(h, (unsigned int)r1);
  h = mix32(h, (unsigned int)r2);
  h = mix32(h, (unsigned int)r3);
  h = mix32(h, (unsigned int)r4);
  h = mix32(h, (unsigned int)r5);
  h = mix32(h, (unsigned int)r6);
  h = mix32(h, (unsigned int)r7);
  h = mix32(h, (unsigned int)r8);
  h = mix32(h, r9);
  h = mix32(h, (unsigned int)(x * 100 + y));
  h = mix32(h, (unsigned int)r10);
  h = mix32(h, (unsigned int)r11);
  h = mix32(h, (unsigned int)side_mask);
  return (int)h;
}
)C";

    int sideMask = 0;
    auto touch = [&](int bit, int ret) {
      sideMask |= bit;
      return ret;
    };
    std::uint32_t h = 0x31415926u;
    const int r1 = 0 && touch(1, 1);
    const int r2 = 1 || touch(2, 0);
    const int r3 = 1 && touch(4, 9);
    const int r4 = 0 || touch(8, 7);
    const int r5 = (touch(16, 0) && touch(32, 1)) || touch(64, 5);
    const int r6 = 0 ? touch(128, 11) : touch(256, 22);
    const int r7 = 1 ? touch(512, 33) : touch(1024, 44);
    const int r8 = 3;
    const std::uint32_t r9 = static_cast<std::uint32_t>(-1);
    int x = 10, y = 20;
    *(r3 ? &x : &y) += 5;
    for (std::uint32_t v : {static_cast<std::uint32_t>(r1),
                            static_cast<std::uint32_t>(r2),
                            static_cast<std::uint32_t>(r3),
                            static_cast<std::uint32_t>(r4),
                            static_cast<std::uint32_t>(r5),
                            static_cast<std::uint32_t>(r6),
                            static_cast<std::uint32_t>(r7),
                            static_cast<std::uint32_t>(r8), r9,
                            static_cast<std::uint32_t>(x * 100 + y), 1u, 0u,
                            static_cast<std::uint32_t>(sideMask)}) {
      h = mix32(h, v);
    }
    harness.runCase("directed_ternary_and_short_circuit", src, h);
  }

  // 6. switch (negative/sparse cases, fallthrough, nested in loop) & goto.
  {
    const std::string src = std::string(kMix32C) + R"C(
int classify(int v) {
  int acc = 0;
  switch (v) {
    case -10: acc += 100; break;
    case -1:  acc += 1;
    case 0:   acc += 2; break;
    case 5:   acc += 50;
    case 6:   acc += 60;
    case 7:   acc += 70; break;
    case 500: acc += 500; break;
    default:  acc += 999; break;
  }
  return acc;
}

int main(void) {
  unsigned int h = 0x27182818U;
  int inputs[8] = {-10, -1, 0, 5, 6, 7, 500, 42};
  int i;
  for (i = 0; i < 8; i++) {
    int c = classify(inputs[i]);
    switch (i) {
      case 2: continue;
      case 4: c += 7; break;
      default: c += i; break;
    }
    h = mix32(h, (unsigned int)c);
  }

  int count = 0;
  int sum = 0;
  goto enter_loop;
skipped_block:
  sum += 100000;
enter_loop:
  count++;
  sum += count * count;
  if (count < 6) goto enter_loop;

  int escaped = 0;
  for (i = 0; i < 5; i++) {
    int j;
    for (j = 0; j < 5; j++) {
      escaped++;
      if (i == 2 && j == 3) goto exit_nested;
    }
  }
  goto skipped_block;
exit_nested:
  h = mix32(h, (unsigned int)sum);
  h = mix32(h, (unsigned int)escaped);
  return (int)h;
}
)C";

    auto classify = [](int v) {
      int acc = 0;
      switch (v) {
        case -10: acc += 100; break;
        case -1: acc += 1; [[fallthrough]];
        case 0: acc += 2; break;
        case 5: acc += 50; [[fallthrough]];
        case 6: acc += 60; [[fallthrough]];
        case 7: acc += 70; break;
        case 500: acc += 500; break;
        default: acc += 999; break;
      }
      return acc;
    };
    std::uint32_t h = 0x27182818u;
    const std::array<int, 8> inputs = {-10, -1, 0, 5, 6, 7, 500, 42};
    for (int i = 0; i < 8; ++i) {
      int c = classify(inputs[i]);
      if (i == 2) continue;
      if (i == 4) c += 7;
      else c += i;
      h = mix32(h, static_cast<std::uint32_t>(c));
    }
    int sum = 0;
    for (int k = 1; k <= 6; ++k) sum += k * k;
    int escaped = 0;
    for (int i = 0; i < 5; ++i) {
      bool done = false;
      for (int j = 0; j < 5; ++j) {
        ++escaped;
        if (i == 2 && j == 3) {
          done = true;
          break;
        }
      }
      if (done) break;
    }
    h = mix32(h, static_cast<std::uint32_t>(sum));
    h = mix32(h, static_cast<std::uint32_t>(escaped));
    harness.runCase("directed_switch_and_goto", src, h);
  }

  // 7. Structs, unions, and signed/unsigned bit-fields.
  {
    const std::string src = std::string(kMix32C) + R"C(
struct Inner { int x; int y; };
struct Outer {
  struct Inner in;
  unsigned int low : 3;
  signed int delta : 5;
  unsigned int : 4;
  unsigned int mid : 12;
  unsigned int : 0;
  _Bool ready : 1;
  unsigned int wide : 31;
};
struct OverlayBits {
  unsigned int lo : 8;
  signed int hi : 8;
};
union Overlay {
  unsigned int u;
  int s;
  struct OverlayBits bf;
};

struct Outer bump_outer(struct Outer o) {
  o.in.x += 3;
  o.low++;
  o.delta -= 2;
  o.mid += 0x105U;
  o.wide >>= 4;
  return o;
}

int main(void) {
  unsigned int h = 0x55aa33ccU;
  struct Outer o = {
    .in = {.x = 10, .y = -4},
    .low = 7U,
    .delta = -3,
    .mid = 0x234U,
    .ready = 1,
    .wide = 0x76543210U
  };
  struct Outer r = bump_outer(o);
  h = mix32(h, (unsigned int)r.in.x);
  h = mix32(h, (unsigned int)r.in.y);
  h = mix32(h, r.low);
  h = mix32(h, (unsigned int)r.delta);
  h = mix32(h, r.mid);
  h = mix32(h, (unsigned int)r.ready);
  h = mix32(h, r.wide);

  union Overlay ov;
  ov.u = 0xfffffeabU;
  h = mix32(h, (unsigned int)ov.s);
  h = mix32(h, ov.bf.lo);
  h = mix32(h, (unsigned int)ov.bf.hi);

  struct Outer cl = (struct Outer){{1, 2}, 5U, 12, 99U, 0, 12345U};
  h = mix32(h, (unsigned int)(cl.in.x + cl.in.y + cl.delta));
  h = mix32(h, cl.low + cl.mid + cl.wide);
  return (int)h;
}
)C";

    std::uint32_t h = 0x55aa33ccu;
    const std::int32_t rx = 13;
    const std::int32_t ry = -4;
    const std::uint32_t rlow = truncUnsignedBits(7u + 1u, 3);
    const std::int32_t rdelta = truncSignedBits(static_cast<std::uint32_t>(-3 - 2), 5);
    const std::uint32_t rmid = truncUnsignedBits(0x234u + 0x105u, 12);
    const std::uint32_t rready = 1u;
    const std::uint32_t rwide = truncUnsignedBits(0x76543210u >> 4, 31);
    h = mix32(h, static_cast<std::uint32_t>(rx));
    h = mix32(h, static_cast<std::uint32_t>(ry));
    h = mix32(h, rlow);
    h = mix32(h, static_cast<std::uint32_t>(rdelta));
    h = mix32(h, rmid);
    h = mix32(h, rready);
    h = mix32(h, rwide);

    const std::uint32_t ovu = 0xfffffeabu;
    h = mix32(h, ovu);
    h = mix32(h, ovu & 0xffu);
    h = mix32(h, static_cast<std::uint32_t>(truncSignedBits(ovu >> 8, 8)));

    h = mix32(h, static_cast<std::uint32_t>(1 + 2 + 12));
    h = mix32(h, 5u + 99u + 12345u);
    harness.runCase("directed_structs_unions_bitfields", src, h);
  }

  // 8. Negative array subscripting p[-k] and commutative k[a].
  {
    const std::string src = std::string(kMix32C) + R"C(
int main(void) {
  unsigned int h = 0x77771111U;
  int a[8] = {10, 20, 30, 40, 50, 60, 70, 80};
  int *p = a + 4;
  2[a] = 35;
  p[-1] += 11;
  (-2)[p] *= 2;
  int old = 5[a]++;
  int pre = --p[-4];
  int diff1 = p - a;
  int diff2 = (a + 7) - (p - 2);
  int i;
  for (i = 0; i < 8; i++) {
    h = mix32(h, (unsigned int)i[a]);
  }
  h = mix32(h, (unsigned int)old);
  h = mix32(h, (unsigned int)pre);
  h = mix32(h, (unsigned int)diff1);
  h = mix32(h, (unsigned int)diff2);
  h = mix32(h, (unsigned int)((p - 3)[2]));
  return (int)h;
}
)C";

    std::uint32_t h = 0x77771111u;
    std::array<int, 8> a = {10, 20, 30, 40, 50, 60, 70, 80};
    a[2] = 35;
    a[3] += 11;
    a[2] *= 2;
    const int old = a[5]++;
    const int pre = --a[0];
    for (int v : a) h = mix32(h, static_cast<std::uint32_t>(v));
    h = mix32(h, static_cast<std::uint32_t>(old));
    h = mix32(h, static_cast<std::uint32_t>(pre));
    h = mix32(h, 4u);
    h = mix32(h, 5u);
    h = mix32(h, static_cast<std::uint32_t>(a[3]));
    harness.runCase("directed_negative_and_commutative_subscripts", src, h);
  }

  // 9. Function pointers, tables, higher-order return, null check, postfix.
  {
    const std::string src = std::string(kMix32C) + R"C(
typedef int (*binop_t)(int, int);

int op_add(int a, int b) { return a + b; }
int op_sub(int a, int b) { return a - b; }
int op_mul(int a, int b) { return a * b; }
int op_xor(int a, int b) { return a ^ b; }

binop_t pick_op(int which) {
  if (which == 0) return op_add;
  if (which == 1) return op_sub;
  if (which == 2) return op_mul;
  return op_xor;
}

int apply(binop_t fn, int a, int b) {
  if (fn == (void *)0) return -1;
  return fn(a, b);
}

int main(void) {
  unsigned int h = 0x99887766U;
  binop_t table[4] = {op_add, op_sub, op_mul, op_xor};
  binop_t *pp = table;
  int i;
  for (i = 0; i < 4; i++) {
    int r = (*pp++)(17 + i * 3, 5 + i);
    h = mix32(h, (unsigned int)r);
    h = mix32(h, (unsigned int)apply(pick_op(i), 20 - i, 4 + i));
  }
  h = mix32(h, (unsigned int)apply((void *)0, 1, 2));
  return (int)h;
}
)C";

    std::uint32_t h = 0x99887766u;
    auto eval = [](int idx, int a, int b) {
      if (idx == 0) return a + b;
      if (idx == 1) return a - b;
      if (idx == 2) return a * b;
      return a ^ b;
    };
    for (int i = 0; i < 4; ++i) {
      h = mix32(h, static_cast<std::uint32_t>(eval(i, 17 + i * 3, 5 + i)));
      h = mix32(h, static_cast<std::uint32_t>(eval(i, 20 - i, 4 + i)));
    }
    h = mix32(h, static_cast<std::uint32_t>(-1));
    harness.runCase("directed_function_pointers", src, h);
  }

  // 10. Recursion (tree, Euclidean GCD, mutual recursion, struct-by-value).
  {
    const std::string src = std::string(kMix32C) + R"C(
struct Pair { int a; int b; };

int fib(int n) {
  if (n <= 1) return n;
  return fib(n - 1) + fib(n - 2);
}

int gcd(int a, int b) {
  if (b == 0) return a;
  return gcd(b, a % b);
}

int is_odd(int n);
int is_even(int n) {
  if (n == 0) return 1;
  return is_odd(n - 1);
}
int is_odd(int n) {
  if (n == 0) return 0;
  return is_even(n - 1);
}

struct Pair rec_pair(int depth, struct Pair p) {
  if (depth == 0) return p;
  struct Pair next = {p.a + depth, p.b ^ (depth * 7)};
  return rec_pair(depth - 1, next);
}

int main(void) {
  unsigned int h = 0x11223344U;
  h = mix32(h, (unsigned int)fib(10));
  h = mix32(h, (unsigned int)gcd(1071, 462));
  h = mix32(h, (unsigned int)gcd(252, 105));
  h = mix32(h, (unsigned int)(is_even(14) * 10 + is_odd(13) * 2 + is_even(7)));
  struct Pair p = rec_pair(6, (struct Pair){3, 5});
  h = mix32(h, (unsigned int)p.a);
  h = mix32(h, (unsigned int)p.b);
  return (int)h;
}
)C";

    std::uint32_t h = 0x11223344u;
    h = mix32(h, 55u);   // fib(10)
    h = mix32(h, 21u);   // gcd(1071, 462)
    h = mix32(h, 21u);   // gcd(252, 105)
    h = mix32(h, 12u);   // 1*10 + 1*2 + 0
    int pa = 3, pb = 5;
    for (int d = 6; d >= 1; --d) {
      pa += d;
      pb ^= (d * 7);
    }
    h = mix32(h, static_cast<std::uint32_t>(pa));
    h = mix32(h, static_cast<std::uint32_t>(pb));
    harness.runCase("directed_recursion", src, h);
  }

  // 11. _Generic selection (lvalues, promotions, zero side effects).
  {
    const std::string src = std::string(kMix32C) + R"C(
struct Tag { int v; };
int effects = 0;

int boom(void) {
  effects++;
  return 999;
}

int main(void) {
  unsigned int h = 0x55667788U;
  int i = 10;
  unsigned int u = 20U;
  char c = 'A';
  short s = 7;
  int *ip = &i;
  struct Tag t = {33};

  _Generic(i, int: i, default: t.v) = 15;
  int *sel = &_Generic(u, unsigned int: i, default: t.v);
  *sel += 4;

  h = mix32(h, (unsigned int)i);
  h = mix32(h, (unsigned int)_Generic(i, int: 1, unsigned int: 2, default: boom()));
  h = mix32(h, (unsigned int)_Generic(u, int: boom(), unsigned int: 2, default: 0));
  h = mix32(h, (unsigned int)_Generic(c, char: 3, int: boom(), default: 0));
  h = mix32(h, (unsigned int)_Generic(+c, int: 4, char: boom(), default: 0));
  h = mix32(h, (unsigned int)_Generic(s, short: 5, int: boom(), default: 0));
  h = mix32(h, (unsigned int)_Generic(ip, int *: 6, default: boom()));
  h = mix32(h, (unsigned int)_Generic(t, struct Tag: t.v, default: boom()));
  h = mix32(h, (unsigned int)_Generic(boom(), int: 77, default: 0));
  h = mix32(h, (unsigned int)effects);
  return (int)h;
}
)C";

    std::uint32_t h = 0x55667788u;
    for (std::uint32_t v : {19u, 1u, 2u, 3u, 4u, 5u, 6u, 33u, 77u, 0u}) {
      h = mix32(h, v);
    }
    harness.runCase("directed_generic", src, h);
  }

  // 12. _Atomic scalars, <stdatomic.h>, and atomic aggregates (including 28-word).
  {
    const std::string src = std::string(kMix32C) + R"C(
#include <stdatomic.h>

struct Pair { int x; int y; };
struct Big28 { int w[28]; };

_Atomic int g_counter = 10;
unsigned int _Atomic g_flags = 0xf0U;
_Atomic(struct Pair) g_pair = {3, 4};
_Atomic(struct Big28) g_big;

int main(void) {
  unsigned int h = 0x33445566U;
  int old_add = atomic_fetch_add(&g_counter, 5);
  int old_sub = atomic_fetch_sub(&g_counter, 2);
  unsigned int old_or = atomic_fetch_or(&g_flags, 0x0fU);
  unsigned int old_xor = atomic_fetch_xor(&g_flags, 0x33U);
  unsigned int old_and = atomic_fetch_and(&g_flags, 0xfeU);

  int expected = 99;
  int cas_fail = atomic_compare_exchange_strong(&g_counter, &expected, 100);
  int cas_ok = atomic_compare_exchange_strong(&g_counter, &expected, 42);
  int exch = atomic_exchange(&g_counter, 77);
  g_counter++;
  --g_counter;

  struct Pair p_old = atomic_exchange(&g_pair, (struct Pair){11, 13});
  struct Pair p_exp = {11, 13};
  int p_cas = atomic_compare_exchange_strong(&g_pair, &p_exp, (struct Pair){17, 19});
  struct Pair p_cur = atomic_load(&g_pair);

  struct Big28 b1;
  struct Big28 b2;
  int i;
  for (i = 0; i < 28; i++) {
    b1.w[i] = i * 3 + 1;
    b2.w[i] = i * 5 + 2;
  }
  atomic_store(&g_big, b1);
  struct Big28 b_old = atomic_exchange(&g_big, b2);
  struct Big28 b_exp = b2;
  int b_cas = atomic_compare_exchange_strong(&g_big, &b_exp, b1);
  struct Big28 b_cur = atomic_load(&g_big);

  h = mix32(h, (unsigned int)old_add);
  h = mix32(h, (unsigned int)old_sub);
  h = mix32(h, old_or);
  h = mix32(h, old_xor);
  h = mix32(h, old_and);
  h = mix32(h, (unsigned int)cas_fail);
  h = mix32(h, (unsigned int)expected);
  h = mix32(h, (unsigned int)cas_ok);
  h = mix32(h, (unsigned int)exch);
  h = mix32(h, (unsigned int)atomic_load(&g_counter));
  h = mix32(h, atomic_load(&g_flags));
  h = mix32(h, (unsigned int)(p_old.x * 100 + p_old.y));
  h = mix32(h, (unsigned int)p_cas);
  h = mix32(h, (unsigned int)(p_cur.x * 100 + p_cur.y));
  h = mix32(h, (unsigned int)b_cas);
  for (i = 0; i < 28; i++) {
    h = mix32(h, (unsigned int)b_old.w[i]);
    h = mix32(h, (unsigned int)b_cur.w[i]);
  }
  return (int)h;
}
)C";

    std::uint32_t h = 0x33445566u;
    // g_counter: 10 -> +5 = 15 (old 10) -> -2 = 13 (old 15)
    // g_flags: 0xf0 -> |0x0f = 0xff (old 0xf0) -> ^0x33 = 0xcc (old 0xff)
    //          -> &0xfe = 0xcc (old 0xcc)
    // cas_fail: expected=99 != 13 -> returns 0, expected becomes 13
    // cas_ok: expected=13 == 13 -> returns 1, counter becomes 42
    // exch: returns 42, counter becomes 77; ++ then -- -> 77
    for (std::uint32_t v : {10u, 15u, 0xf0u, 0xffu, 0xccu, 0u, 13u, 1u, 42u,
                            77u, 0xccu, 304u, 1u, 1719u, 1u}) {
      h = mix32(h, v);
    }
    for (int i = 0; i < 28; ++i) {
      h = mix32(h, static_cast<std::uint32_t>(i * 3 + 1));
      h = mix32(h, static_cast<std::uint32_t>(i * 3 + 1));
    }
    harness.runCase("directed_atomic", src, h, 1, {}, 1000000);
  }

  // 13. 2-node remote scalar calls, deferred futures, indirect fn ptr, nested ping-pong.
  {
    const std::string src = std::string(kMix32C) + R"C(
typedef int (*worker_fn)(int, int);

int leaf_on_zero(int x) {
  return x * 3 + computer() * 10 + 7;
}

int remote_work(int a, int b) {
  return a * 11 + b * 5 + computer() * 100;
}

int bounce(int x) {
  return leaf_on_zero(x + computer())@0 + computer() * 50;
}

int main(void) {
  unsigned int h = 0x0f1e2d3cU;
  int f1;
  int f2;
  int f3;
  f1 = remote_work(3, 4)@1;
  f2 = remote_work(7, 9)@1;
  worker_fn fp = remote_work;
  f3 = fp(11, 2)@1;
  int b = bounce(5)@1;

  h = mix32(h, (unsigned int)f1);
  h = mix32(h, (unsigned int)f2);
  h = mix32(h, (unsigned int)f3);
  h = mix32(h, (unsigned int)b);
  return (int)h;
}
)C";

    std::uint32_t h = 0x0f1e2d3cu;
    const int f1 = 3 * 11 + 4 * 5 + 100;
    const int f2 = 7 * 11 + 9 * 5 + 100;
    const int f3 = 11 * 11 + 2 * 5 + 100;
    const int b = ((5 + 1) * 3 + 0 * 10 + 7) + 1 * 50;
    h = mix32(h, static_cast<std::uint32_t>(f1));
    h = mix32(h, static_cast<std::uint32_t>(f2));
    h = mix32(h, static_cast<std::uint32_t>(f3));
    h = mix32(h, static_cast<std::uint32_t>(b));
    harness.runCase(
        "directed_remote_scalar_and_futures", src, h, 2,
        {MemoryCheck{0, 0, nil(), "node 0 word 0 untouched"}}, 1000000);
  }

  // 14. 2-node void remote calls explicitly checking 0:0 == 0 (nil()).
  {
    const std::string src = std::string(kMix32C) + R"C(
unsigned int remote_acc = 0x10203040U;
int remote_calls = 0;

void void_step(int delta, unsigned int salt) {
  remote_calls++;
  remote_acc = mix32(remote_acc, (unsigned int)(delta + computer() * 13) ^ salt);
}

void void_tail(int x) {
  remote_calls += x;
}

unsigned int read_remote_state(void) {
  return mix32(remote_acc, (unsigned int)remote_calls);
}

int main(void) {
  void_step(11, 0x111U)@1;
  void_step(-7, 0x222U)@1;
  void_step(42, 0x333U)@1;
  unsigned int snapshot = read_remote_state()@1;
  void_tail(5)@1;
  return (int)snapshot;
}
)C";

    std::uint32_t acc = 0x10203040u;
    acc = mix32(acc, static_cast<std::uint32_t>(11 + 13) ^ 0x111u);
    acc = mix32(acc, static_cast<std::uint32_t>(-7 + 13) ^ 0x222u);
    acc = mix32(acc, static_cast<std::uint32_t>(42 + 13) ^ 0x333u);
    const std::uint32_t expected = mix32(acc, 3u);
    harness.runCase(
        "directed_remote_void_calls", src, expected, 2,
        {MemoryCheck{0, 0, nil(), "void remote calls must leave 0:0 == 0"}},
        1000000);
  }

  // 15. 2-node 31-word and 36-word remote aggregates passed & returned by value.
  {
    const std::string src = std::string(kMix32C) + R"C(
struct Big31 { int w[31]; };
struct Big36 { int w[36]; };

struct Big31 transform31(struct Big31 v, int bias) {
  int i;
  for (i = 0; i < 31; i++) {
    v.w[i] = v.w[i] + bias + i * 2 + computer() * 1000;
  }
  return v;
}

struct Big36 transform36(struct Big36 v, int salt) {
  int i;
  for (i = 0; i < 36; i++) {
    v.w[i] = (v.w[i] ^ salt) + i * 3 + computer() * 500;
  }
  return v;
}

int main(void) {
  struct Big31 a;
  struct Big36 b;
  int i;
  for (i = 0; i < 31; i++) a.w[i] = i * 7 - 15;
  for (i = 0; i < 36; i++) b.w[i] = i * 11 + 100;

  struct Big31 ra = transform31(a, 13)@1;
  struct Big36 rb = transform36(b, 0x5a5)@1;

  unsigned int h = 0x42424242U;
  for (i = 0; i < 31; i++) h = mix32(h, (unsigned int)ra.w[i]);
  for (i = 0; i < 36; i++) h = mix32(h, (unsigned int)rb.w[i]);
  return (int)h;
}
)C";

    std::uint32_t h = 0x42424242u;
    for (int i = 0; i < 31; ++i) {
      const int v = (i * 7 - 15) + 13 + i * 2 + 1000;
      h = mix32(h, static_cast<std::uint32_t>(v));
    }
    for (int i = 0; i < 36; ++i) {
      const int v = ((i * 11 + 100) ^ 0x5a5) + i * 3 + 500;
      h = mix32(h, static_cast<std::uint32_t>(v));
    }
    harness.runCase(
        "directed_remote_aggregates_31_and_36", src, h, 2,
        {MemoryCheck{0, 0, nil(), "36-word remote aggregate leaves 0:0 == 0"}},
        3000000);
  }
}

// ---------------------------------------------------------------------------
// Part B: Deterministic Value-Guided UB-Free Randomized C Program Generator
// ---------------------------------------------------------------------------

struct OracleState {
  std::array<std::int32_t, 4> s{};
  std::array<std::uint32_t, 4> u{};
  std::array<std::int32_t, 2> gs{};
  std::array<std::uint32_t, 2> gu{};
  std::array<std::int32_t, 8> arr{};
  std::int32_t stA = 0;
  std::uint32_t stB = 0;
  std::uint32_t bfU = 0;  // 7-bit unsigned
  std::int32_t bfS = 0;   // 6-bit signed
  std::int32_t atom = 0;
  std::int32_t trace = 0;
};

struct GenExpr {
  std::string code;
  bool isUnsigned = false;
  std::uint32_t value = 0;
};

class RandomProgramGenerator {
 public:
  explicit RandomProgramGenerator(std::uint32_t seed) : rng_(seed) {}

  std::pair<std::string, std::uint32_t> generateSingleNode() {
    // Initialize state with varied values (including edge-ish bit patterns).
    for (std::size_t i = 0; i < 4; ++i) {
      state_.s[i] = randomBoundedSigned(-50000, 50000);
      state_.u[i] = randomEdgeOrAnyUint();
    }
    for (std::size_t i = 0; i < 2; ++i) {
      state_.gs[i] = randomBoundedSigned(-10000, 10000);
      state_.gu[i] = randomEdgeOrAnyUint();
    }
    for (std::size_t i = 0; i < 8; ++i) {
      state_.arr[i] = randomBoundedSigned(-2000, 2000);
    }
    state_.stA = randomBoundedSigned(-1000, 1000);
    state_.stB = randomEdgeOrAnyUint();
    state_.bfU = truncUnsignedBits(rng_(), 7);
    state_.bfS = truncSignedBits(rng_(), 6);
    state_.atom = randomBoundedSigned(-1000, 1000);
    state_.trace = 0;

    std::ostringstream out;
    out << "#include <stdatomic.h>\n" << kMix32C << R"C(
struct Mix {
  int a;
  unsigned int b;
  unsigned int bf_u : 7;
  signed int bf_s : 6;
};

int trace_acc = 0;
int gs0, gs1;
unsigned int gu0, gu1;

static int bump_trace(int delta, int ret) {
  trace_acc = trace_acc + delta;
  return ret;
}

static int fn_add(int a, int b) { return a + b; }
static int fn_sub(int a, int b) { return a - b; }
static int fn_xor(int a, int b) { return a ^ b; }

int main(void) {
)C";

    out << "  gs0 = " << formatSignedLit(state_.gs[0]) << ";\n";
    out << "  gs1 = " << formatSignedLit(state_.gs[1]) << ";\n";
    out << "  gu0 = " << formatUnsignedLit(state_.gu[0]) << ";\n";
    out << "  gu1 = " << formatUnsignedLit(state_.gu[1]) << ";\n";
    for (std::size_t i = 0; i < 4; ++i) {
      out << "  int s" << i << " = " << formatSignedLit(state_.s[i]) << ";\n";
    }
    for (std::size_t i = 0; i < 4; ++i) {
      out << "  unsigned int u" << i << " = " << formatUnsignedLit(state_.u[i])
          << ";\n";
    }
    out << "  int arr[8] = {";
    for (std::size_t i = 0; i < 8; ++i) {
      if (i > 0) out << ", ";
      out << formatSignedLit(state_.arr[i]);
    }
    out << "};\n";
    out << "  int *ptr = arr + 4;\n";
    out << "  struct Mix st = {" << formatSignedLit(state_.stA) << ", "
        << formatUnsignedLit(state_.stB) << ", "
        << formatUnsignedLit(state_.bfU) << ", "
        << formatSignedLit(state_.bfS) << "};\n";
    out << "  _Atomic int atom = " << formatSignedLit(state_.atom) << ";\n";
    out << "  int (*fns[3])(int, int) = {fn_add, fn_sub, fn_xor};\n";
    out << "  char ch = 5;\n";

    constexpr int kStatementCount = 22;
    for (int step = 0; step < kStatementCount; ++step) {
      out << emitStatement("  ", true);
    }

    // Mix all live state variables identically in C and C++ oracle.
    out << "  unsigned int h = 0xdead0001U;\n";
    std::uint32_t h = 0xdead0001u;
    for (std::size_t i = 0; i < 4; ++i) {
      out << "  h = mix32(h, (unsigned int)s" << i << ");\n";
      h = mix32(h, static_cast<std::uint32_t>(state_.s[i]));
    }
    for (std::size_t i = 0; i < 4; ++i) {
      out << "  h = mix32(h, u" << i << ");\n";
      h = mix32(h, state_.u[i]);
    }
    out << "  h = mix32(h, (unsigned int)gs0);\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.gs[0]));
    out << "  h = mix32(h, (unsigned int)gs1);\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.gs[1]));
    out << "  h = mix32(h, gu0);\n";
    h = mix32(h, state_.gu[0]);
    out << "  h = mix32(h, gu1);\n";
    h = mix32(h, state_.gu[1]);
    for (std::size_t i = 0; i < 8; ++i) {
      out << "  h = mix32(h, (unsigned int)arr[" << i << "]);\n";
      h = mix32(h, static_cast<std::uint32_t>(state_.arr[i]));
    }
    out << "  h = mix32(h, (unsigned int)st.a);\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.stA));
    out << "  h = mix32(h, st.b);\n";
    h = mix32(h, state_.stB);
    out << "  h = mix32(h, st.bf_u);\n";
    h = mix32(h, state_.bfU);
    out << "  h = mix32(h, (unsigned int)st.bf_s);\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.bfS));
    out << "  h = mix32(h, (unsigned int)atomic_load(&atom));\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.atom));
    out << "  h = mix32(h, (unsigned int)trace_acc);\n";
    h = mix32(h, static_cast<std::uint32_t>(state_.trace));
    out << "  return (int)h;\n}\n";
    return {out.str(), h};
  }

 private:
  std::int32_t randomBoundedSigned(std::int32_t lo, std::int32_t hi) {
    const std::uint64_t span =
        static_cast<std::uint64_t>(std::int64_t{hi} - std::int64_t{lo}) + 1ull;
    return static_cast<std::int32_t>(std::int64_t{lo}
                                     + static_cast<std::int64_t>(rng_() % span));
  }

  std::uint32_t randomEdgeOrAnyUint() {
    switch (rng_() % 8u) {
      case 0: return 0u;
      case 1: return 1u;
      case 2: return 0x7fffffffu;
      case 3: return 0x80000000u;
      case 4: return 0xffffffffu;
      default: return rng_();
    }
  }

  static bool fitsInt32(std::int64_t v) {
    return v >= std::numeric_limits<std::int32_t>::min()
        && v <= std::numeric_limits<std::int32_t>::max();
  }

  GenExpr genAtom(bool wantUnsigned) {
    const std::uint32_t choice = rng_() % 10u;
    if (wantUnsigned) {
      if (choice < 4) {
        const std::size_t idx = rng_() % 4u;
        return {"u" + std::to_string(idx), true, state_.u[idx]};
      }
      if (choice < 6) {
        const std::size_t idx = rng_() % 2u;
        return {"gu" + std::to_string(idx), true, state_.gu[idx]};
      }
      if (choice == 6) {
        return {"st.b", true, state_.stB};
      }
      if (choice == 7) {
        return {"st.bf_u", true, state_.bfU};
      }
      const std::uint32_t lit = randomEdgeOrAnyUint();
      return {formatUnsignedLit(lit), true, lit};
    }

    if (choice < 4) {
      const std::size_t idx = rng_() % 4u;
      return {"s" + std::to_string(idx), false,
              static_cast<std::uint32_t>(state_.s[idx])};
    }
    if (choice == 4) {
      const std::size_t idx = rng_() % 2u;
      return {"gs" + std::to_string(idx), false,
              static_cast<std::uint32_t>(state_.gs[idx])};
    }
    if (choice == 5) {
      // Negative subscript through ptr = arr + 4 (valid offsets -4..3).
      const int off = -static_cast<int>((rng_() % 4u) + 1u);
      const std::size_t idx = static_cast<std::size_t>(4 + off);
      return {"ptr[" + std::to_string(off) + "]", false,
              static_cast<std::uint32_t>(state_.arr[idx])};
    }
    if (choice == 6) {
      // Commutative subscript k[arr].
      const std::size_t idx = rng_() % 8u;
      return {std::to_string(idx) + "[arr]", false,
              static_cast<std::uint32_t>(state_.arr[idx])};
    }
    if (choice == 7) {
      return {"st.bf_s", false, static_cast<std::uint32_t>(state_.bfS)};
    }
    if (choice == 8) {
      // _Generic with unary + promotion on char.
      return {"_Generic(+ch, int: st.a, char: 999, default: -1)", false,
              static_cast<std::uint32_t>(state_.stA)};
    }
    const std::int32_t lit = randomBoundedSigned(-20000, 20000);
    return {formatSignedLit(lit), false, static_cast<std::uint32_t>(lit)};
  }

  GenExpr genExpr(int depth, bool wantUnsigned, bool allowSideEffects) {
    if (depth <= 0 || (rng_() % 4u) == 0u) {
      return genAtom(wantUnsigned);
    }

    const std::uint32_t kind = rng_() % 10u;

    // Ternary ?:
    if (kind == 0) {
      GenExpr cond = genExpr(depth - 1, false, false);
      const bool taken = cond.value != 0;
      const OracleState savedBefore = state_;
      GenExpr thenE = genExpr(depth - 1, wantUnsigned, allowSideEffects && taken);
      const OracleState afterThen = state_;
      state_ = savedBefore;
      GenExpr elseE = genExpr(depth - 1, wantUnsigned, allowSideEffects && !taken);
      state_ = taken ? afterThen : state_;
      return {"(" + cond.code + " ? " + thenE.code + " : " + elseE.code + ")",
              wantUnsigned, taken ? thenE.value : elseE.value};
    }

    // Short-circuit && or || (produces signed int 0 or 1).
    if (kind == 1 && !wantUnsigned) {
      const bool isAnd = (rng_() % 2u) == 0u;
      GenExpr lhs = genExpr(depth - 1, (rng_() % 2u) == 0u, false);
      const bool lhsTrue = lhs.value != 0;
      const bool evalRhs = isAnd ? lhsTrue : !lhsTrue;
      std::string rhsCode;
      bool rhsTrue = false;
      if (allowSideEffects && (rng_() % 2u) == 0u) {
        const int delta = randomBoundedSigned(1, 13);
        const int ret = static_cast<int>(rng_() % 2u);
        if (evalRhs && fitsInt32(std::int64_t{state_.trace} + delta)) {
          state_.trace += delta;
        } else if (evalRhs) {
          // Avoid overflow on trace_acc.
          return lhs;
        }
        rhsCode = "bump_trace(" + std::to_string(delta) + ", "
                + std::to_string(ret) + ")";
        rhsTrue = ret != 0;
      } else {
        GenExpr rhs = genExpr(depth - 1, false, false);
        rhsCode = rhs.code;
        rhsTrue = rhs.value != 0;
      }
      const bool res = isAnd ? (lhsTrue && rhsTrue) : (lhsTrue || rhsTrue);
      return {"(" + lhs.code + (isAnd ? " && " : " || ") + rhsCode + ")", false,
              res ? 1u : 0u};
    }

    // Unsigned modulo by power of 2 >= 64.
    if (kind == 2 && wantUnsigned) {
      static constexpr std::array<std::uint32_t, 8> kPow2 = {
          64u, 128u, 256u, 512u, 1024u, 2048u, 4096u, 65536u};
      const std::uint32_t d = kPow2[rng_() % kPow2.size()];
      GenExpr lhs = genExpr(depth - 1, true, allowSideEffects);
      return {"(" + lhs.code + " % " + formatUnsignedLit(d) + ")", true,
              lhs.value % d};
    }

    // Shifts.
    if (kind == 3) {
      GenExpr lhs = genExpr(depth - 1, wantUnsigned, allowSideEffects);
      const unsigned shift = rng_() % 32u;
      if (wantUnsigned) {
        const bool left = (rng_() % 2u) == 0u;
        const std::uint32_t val =
            left ? (lhs.value << shift) : (lhs.value >> shift);
        return {"(" + lhs.code + (left ? " << " : " >> ")
                    + std::to_string(shift) + ")",
                true, val};
      }
      const std::int32_t sv = static_cast<std::int32_t>(lhs.value);
      const bool tryLeft = (rng_() % 3u) == 0u;
      if (tryLeft && sv >= 0 && shift < 31u
          && (std::int64_t{sv} << shift)
                 <= std::numeric_limits<std::int32_t>::max()) {
        return {"(" + lhs.code + " << " + std::to_string(shift) + ")", false,
                static_cast<std::uint32_t>(sv << shift)};
      }
      return {"(" + lhs.code + " >> " + std::to_string(shift) + ")", false,
              static_cast<std::uint32_t>(sv >> shift)};
    }

    // Comparison (returns int 0 or 1).
    if (kind == 4 && !wantUnsigned) {
      const bool cmpUnsigned = (rng_() % 2u) == 0u;
      GenExpr lhs = genExpr(depth - 1, cmpUnsigned, false);
      GenExpr rhs = genExpr(depth - 1, cmpUnsigned, false);
      const unsigned op = rng_() % 6u;
      static constexpr const char* kOps[6] = {"<", "<=", ">", ">=", "==", "!="};
      bool res = false;
      if (cmpUnsigned) {
        if (op == 0) res = lhs.value < rhs.value;
        else if (op == 1) res = lhs.value <= rhs.value;
        else if (op == 2) res = lhs.value > rhs.value;
        else if (op == 3) res = lhs.value >= rhs.value;
        else if (op == 4) res = lhs.value == rhs.value;
        else res = lhs.value != rhs.value;
      } else {
        const auto a = static_cast<std::int32_t>(lhs.value);
        const auto b = static_cast<std::int32_t>(rhs.value);
        if (op == 0) res = a < b;
        else if (op == 1) res = a <= b;
        else if (op == 2) res = a > b;
        else if (op == 3) res = a >= b;
        else if (op == 4) res = a == b;
        else res = a != b;
      }
      return {"(" + lhs.code + " " + kOps[op] + " " + rhs.code + ")", false,
              res ? 1u : 0u};
    }

    // Unary ops.
    if (kind == 5) {
      GenExpr inner = genExpr(depth - 1, wantUnsigned, allowSideEffects);
      if (wantUnsigned) {
        if ((rng_() % 2u) == 0u) {
          return {"(-(" + inner.code + "))", true, 0u - inner.value};
        }
        return {"(~(" + inner.code + "))", true, ~inner.value};
      }
      const auto sv = static_cast<std::int32_t>(inner.value);
      if ((rng_() % 2u) == 0u
          && sv != std::numeric_limits<std::int32_t>::min()) {
        return {"(-(" + inner.code + "))", false, static_cast<std::uint32_t>(-sv)};
      }
      return {"(~(" + inner.code + "))", false, ~inner.value};
    }

    // Binary arithmetic / division / remainder / bitwise.
    GenExpr lhs = genExpr(depth - 1, wantUnsigned, false);
    GenExpr rhs = genExpr(depth - 1, wantUnsigned, false);
    const unsigned op = rng_() % 8u;

    if (wantUnsigned) {
      switch (op) {
        case 0:
          return {"(" + lhs.code + " + " + rhs.code + ")", true,
                  lhs.value + rhs.value};
        case 1:
          return {"(" + lhs.code + " - " + rhs.code + ")", true,
                  lhs.value - rhs.value};
        case 2:
          return {"(" + lhs.code + " * " + rhs.code + ")", true,
                  lhs.value * rhs.value};
        case 3:
          if (rhs.value != 0u) {
            return {"(" + lhs.code + " / " + rhs.code + ")", true,
                    lhs.value / rhs.value};
          }
          return {"(" + lhs.code + " / (" + rhs.code + " | 1U))", true,
                  lhs.value / (rhs.value | 1u)};
        case 4:
          if (rhs.value != 0u) {
            return {"(" + lhs.code + " % " + rhs.code + ")", true,
                    lhs.value % rhs.value};
          }
          return {"(" + lhs.code + " % (" + rhs.code + " | 3U))", true,
                  lhs.value % (rhs.value | 3u)};
        case 5:
          return {"(" + lhs.code + " & " + rhs.code + ")", true,
                  lhs.value & rhs.value};
        case 6:
          return {"(" + lhs.code + " | " + rhs.code + ")", true,
                  lhs.value | rhs.value};
        default:
          return {"(" + lhs.code + " ^ " + rhs.code + ")", true,
                  lhs.value ^ rhs.value};
      }
    }

    const std::int32_t a = static_cast<std::int32_t>(lhs.value);
    const std::int32_t b = static_cast<std::int32_t>(rhs.value);
    const std::int64_t a64 = a;
    const std::int64_t b64 = b;
    switch (op) {
      case 0:
        if (fitsInt32(a64 + b64)) {
          return {"(" + lhs.code + " + " + rhs.code + ")", false,
                  static_cast<std::uint32_t>(a + b)};
        }
        return {"(" + lhs.code + " ^ " + rhs.code + ")", false,
                lhs.value ^ rhs.value};
      case 1:
        if (fitsInt32(a64 - b64)) {
          return {"(" + lhs.code + " - " + rhs.code + ")", false,
                  static_cast<std::uint32_t>(a - b)};
        }
        return {"(" + lhs.code + " ^ " + rhs.code + ")", false,
                lhs.value ^ rhs.value};
      case 2:
        if (fitsInt32(a64 * b64)) {
          return {"(" + lhs.code + " * " + rhs.code + ")", false,
                  static_cast<std::uint32_t>(a * b)};
        }
        return {"(" + lhs.code + " & " + rhs.code + ")", false,
                lhs.value & rhs.value};
      case 3:
        if (b != 0
            && !(a == std::numeric_limits<std::int32_t>::min() && b == -1)) {
          return {"(" + lhs.code + " / " + rhs.code + ")", false,
                  static_cast<std::uint32_t>(a / b)};
        }
        return {"(" + lhs.code + " / 7)", false,
                static_cast<std::uint32_t>(a / 7)};
      case 4:
        if (b != 0
            && !(a == std::numeric_limits<std::int32_t>::min() && b == -1)) {
          return {"(" + lhs.code + " % " + rhs.code + ")", false,
                  static_cast<std::uint32_t>(a % b)};
        }
        return {"(" + lhs.code + " % 64)", false,
                static_cast<std::uint32_t>(a % 64)};
      case 5:
        return {"(" + lhs.code + " & " + rhs.code + ")", false,
                lhs.value & rhs.value};
      case 6:
        return {"(" + lhs.code + " | " + rhs.code + ")", false,
                lhs.value | rhs.value};
      default:
        return {"(" + lhs.code + " ^ " + rhs.code + ")", false,
                lhs.value ^ rhs.value};
    }
  }

  std::string emitStatement(const std::string& indent, bool allowControl) {
    const unsigned choice = allowControl ? (rng_() % 10u) : (rng_() % 7u);
    std::ostringstream out;

    switch (choice) {
      case 0: {
        // Signed variable assignment.
        const std::size_t idx = rng_() % 4u;
        GenExpr e = genExpr(3, false, true);
        state_.s[idx] = static_cast<std::int32_t>(e.value);
        out << indent << "s" << idx << " = " << e.code << ";\n";
        return out.str();
      }
      case 1: {
        // Unsigned variable assignment or compound %= power-of-2 >= 64.
        const std::size_t idx = rng_() % 4u;
        if ((rng_() % 3u) == 0u) {
          static constexpr std::array<std::uint32_t, 5> kPow2 = {
              64u, 128u, 256u, 512u, 4096u};
          const std::uint32_t d = kPow2[rng_() % kPow2.size()];
          state_.u[idx] %= d;
          out << indent << "u" << idx << " %= " << formatUnsignedLit(d) << ";\n";
        } else {
          GenExpr e = genExpr(3, true, true);
          state_.u[idx] = e.value;
          out << indent << "u" << idx << " = " << e.code << ";\n";
        }
        return out.str();
      }
      case 2: {
        // Unsigned ++ / -- around boundary values (dst != idx to avoid
        // unsequenced modification UB in C).
        const std::size_t idx = rng_() % 4u;
        const std::size_t dst = (idx + 1u + (rng_() % 3u)) % 4u;
        if ((rng_() % 2u) == 0u) {
          static constexpr std::array<std::uint32_t, 4> kEdges = {
              0u, 0x7fffffffu, 0x80000000u, 0xffffffffu};
          const std::uint32_t edge = kEdges[rng_() % kEdges.size()];
          state_.u[idx] = edge;
          out << indent << "u" << idx << " = " << formatUnsignedLit(edge)
              << ";\n";
        }
        const unsigned op = rng_() % 4u;
        if (op == 0) {
          const std::uint32_t v = state_.u[idx]++;
          state_.u[dst] ^= v;
          out << indent << "u" << dst << " ^= (u" << idx << "++);\n";
        } else if (op == 1) {
          const std::uint32_t v = ++state_.u[idx];
          state_.u[dst] ^= v;
          out << indent << "u" << dst << " ^= (++u" << idx << ");\n";
        } else if (op == 2) {
          const std::uint32_t v = state_.u[idx]--;
          state_.u[dst] ^= v;
          out << indent << "u" << dst << " ^= (u" << idx << "--);\n";
        } else {
          const std::uint32_t v = --state_.u[idx];
          state_.u[dst] ^= v;
          out << indent << "u" << dst << " ^= (--u" << idx << ");\n";
        }
        return out.str();
      }
      case 3: {
        // Negative or commutative array write.
        GenExpr e = genExpr(2, false, true);
        if ((rng_() % 2u) == 0u) {
          const int off = -static_cast<int>((rng_() % 4u) + 1u);
          const std::size_t idx = static_cast<std::size_t>(4 + off);
          state_.arr[idx] = static_cast<std::int32_t>(e.value);
          out << indent << "ptr[" << off << "] = " << e.code << ";\n";
        } else {
          const std::size_t idx = rng_() % 8u;
          state_.arr[idx] = static_cast<std::int32_t>(e.value);
          out << indent << idx << "[arr] = " << e.code << ";\n";
        }
        return out.str();
      }
      case 4: {
        // Struct and bit-field update (sequentially evaluated so each
        // expression sees the exact post-update state).
        GenExpr eu = genExpr(2, true, false);
        state_.bfU = truncUnsignedBits(eu.value, 7);
        out << indent << "st.bf_u = " << eu.code << ";\n";
        GenExpr es = genExpr(2, false, false);
        state_.bfS = truncSignedBits(es.value, 6);
        out << indent << "st.bf_s = " << es.code << ";\n";
        GenExpr eb = genExpr(2, true, false);
        state_.stB ^= eb.value;
        out << indent << "st.b ^= " << eb.code << ";\n";
        return out.str();
      }
      case 5: {
        // Function pointer call.
        const std::size_t fnIdx = rng_() % 3u;
        const std::size_t dst = rng_() % 4u;
        const std::int32_t a = randomBoundedSigned(-10000, 10000);
        const std::int32_t b = randomBoundedSigned(-10000, 10000);
        std::int32_t res = 0;
        if (fnIdx == 0) res = a + b;
        else if (fnIdx == 1) res = a - b;
        else res = a ^ b;
        state_.s[dst] = res;
        out << indent << "s" << dst << " = fns[" << fnIdx << "]("
            << formatSignedLit(a) << ", " << formatSignedLit(b) << ");\n";
        return out.str();
      }
      case 6: {
        // _Atomic update.
        const std::int32_t mask = randomBoundedSigned(1, 0x7fff);
        const std::size_t dst = rng_() % 2u;
        const std::int32_t old = state_.atom;
        state_.atom ^= mask;
        state_.gs[dst] = old;
        out << indent << "gs" << dst << " = atomic_fetch_xor(&atom, "
            << formatSignedLit(mask) << ");\n";
        return out.str();
      }
      case 7: {
        // if / else with exact state tracking on both branches.
        GenExpr cond = genExpr(2, false, false);
        const bool taken = cond.value != 0;
        const OracleState before = state_;
        const std::string thenCode = emitStatement(indent + "  ", false);
        const OracleState afterThen = state_;
        state_ = before;
        const std::string elseCode = emitStatement(indent + "  ", false);
        state_ = taken ? afterThen : state_;
        out << indent << "if (" << cond.code << ") {\n"
            << thenCode << indent << "} else {\n"
            << elseCode << indent << "}\n";
        return out.str();
      }
      case 8: {
        // Bounded for loop mutating unsigned variable and array element.
        const int trips = static_cast<int>((rng_() % 4u) + 2u);
        const std::size_t uIdx = rng_() % 4u;
        const std::uint32_t stepMul = (rng_() % 29u) | 1u;
        const std::string loopVar = "lv" + std::to_string(loopCounter_++);
        out << indent << "for (int " << loopVar << " = 0; " << loopVar << " < "
            << trips << "; " << loopVar << "++) {\n";
        out << indent << "  u" << uIdx << " = u" << uIdx << " * "
            << formatUnsignedLit(stepMul) << " + (unsigned int)" << loopVar
            << ";\n";
        out << indent << "  arr[" << loopVar << "] ^= (int)(u" << uIdx
            << " & 0xffU);\n";
        out << indent << "}\n";
        for (int k = 0; k < trips; ++k) {
          state_.u[uIdx] = state_.u[uIdx] * stepMul + static_cast<std::uint32_t>(k);
          state_.arr[static_cast<std::size_t>(k)] ^=
              static_cast<std::int32_t>(state_.u[uIdx] & 0xffu);
        }
        return out.str();
      }
      default: {
        // switch with fallthrough and default.
        GenExpr sel = genExpr(2, true, false);
        const std::uint32_t key = sel.value % 5u;
        const std::size_t uIdx = rng_() % 4u;
        const std::uint32_t c0 = rng_();
        const std::uint32_t c1 = rng_();
        const std::uint32_t c2 = rng_();
        const std::uint32_t cd = rng_();
        out << indent << "switch (" << sel.code << " % 5U) {\n"
            << indent << "  case 0U: u" << uIdx << " ^= " << formatUnsignedLit(c0)
            << ";\n"
            << indent << "  case 1U: u" << uIdx << " += " << formatUnsignedLit(c1)
            << "; break;\n"
            << indent << "  case 2U: u" << uIdx << " -= " << formatUnsignedLit(c2)
            << "; break;\n"
            << indent << "  default: u" << uIdx << " ^= " << formatUnsignedLit(cd)
            << "; break;\n"
            << indent << "}\n";
        if (key == 0u) {
          state_.u[uIdx] ^= c0;
          state_.u[uIdx] += c1;
        } else if (key == 1u) {
          state_.u[uIdx] += c1;
        } else if (key == 2u) {
          state_.u[uIdx] -= c2;
        } else {
          state_.u[uIdx] ^= cd;
        }
        return out.str();
      }
    }
  }

  std::mt19937 rng_;
  OracleState state_;
  int loopCounter_ = 0;
};

// Randomized 2-node remote-call generator combining void remote calls,
// deferred scalar futures, and 36-word remote aggregates.
std::pair<std::string, std::uint32_t> generateTwoNodeRemote(std::uint32_t seed) {
  std::mt19937 rng(seed);
  const std::uint32_t initAcc = rng();
  const std::uint32_t v0 = rng();
  const std::uint32_t v1 = rng();
  const std::int32_t a0 = static_cast<std::int32_t>(rng() % 2000u) - 1000;
  const std::int32_t b0 = static_cast<std::int32_t>(rng() % 2000u) - 1000;
  const std::int32_t a1 = static_cast<std::int32_t>(rng() % 2000u) - 1000;
  const std::int32_t b1 = static_cast<std::int32_t>(rng() % 2000u) - 1000;
  const std::uint32_t salt = rng() & 0xffffu;
  std::array<std::int32_t, 36> payload{};
  for (std::size_t i = 0; i < 36; ++i) {
    payload[i] = static_cast<std::int32_t>(rng() % 4000u) - 2000;
  }

  std::ostringstream out;
  out << kMix32C << R"C(
struct Payload36 { int w[36]; };
unsigned int g_acc = )C"
      << formatUnsignedLit(initAcc) << R"C(;

void remote_void(unsigned int x) {
  g_acc = mix32(g_acc, x + (unsigned int)computer());
}

int remote_calc(int a, int b) {
  return a * 7 - b * 3 + computer() * 17;
}

unsigned int remote_read_acc(void) {
  return g_acc;
}

struct Payload36 remote_agg36(struct Payload36 p, unsigned int salt) {
  int i;
  for (i = 0; i < 36; i++) {
    p.w[i] = (int)((unsigned int)p.w[i] ^ (salt + (unsigned int)(i * 13 + computer())));
  }
  return p;
}

int main(void) {
  remote_void()C"
      << formatUnsignedLit(v0) << R"C()@1;
  remote_void()C"
      << formatUnsignedLit(v1) << R"C()@1;
  int r0;
  int r1;
  r0 = remote_calc()C"
      << formatSignedLit(a0) << ", " << formatSignedLit(b0) << R"C()@1;
  r1 = remote_calc()C"
      << formatSignedLit(a1) << ", " << formatSignedLit(b1) << R"C()@1;
  unsigned int acc = remote_read_acc()@1;
  struct Payload36 p = {{)C";
  for (std::size_t i = 0; i < 36; ++i) {
    if (i > 0) out << ", ";
    out << formatSignedLit(payload[i]);
  }
  out << "}};\n"
      << "  struct Payload36 q = remote_agg36(p, " << formatUnsignedLit(salt)
      << ")@1;\n"
      << "  remote_void(99U)@1;\n"
      << "  unsigned int h = 0x51525354U;\n"
      << "  h = mix32(h, (unsigned int)r0);\n"
      << "  h = mix32(h, (unsigned int)r1);\n"
      << "  h = mix32(h, acc);\n"
      << "  for (int i = 0; i < 36; i++) h = mix32(h, (unsigned int)q.w[i]);\n"
      << "  return (int)h;\n}\n";

  // Exact C++ oracle:
  std::uint32_t acc = initAcc;
  acc = mix32(acc, v0 + 1u);
  acc = mix32(acc, v1 + 1u);
  const std::int32_t r0 = a0 * 7 - b0 * 3 + 17;
  const std::int32_t r1 = a1 * 7 - b1 * 3 + 17;
  std::uint32_t h = 0x51525354u;
  h = mix32(h, static_cast<std::uint32_t>(r0));
  h = mix32(h, static_cast<std::uint32_t>(r1));
  h = mix32(h, acc);
  for (std::size_t i = 0; i < 36; ++i) {
    const std::uint32_t transformed =
        static_cast<std::uint32_t>(payload[i])
        ^ (salt + static_cast<std::uint32_t>(i * 13 + 1));
    h = mix32(h, transformed);
  }
  return {out.str(), h};
}

}  // namespace

int main() {
  try {
    Harness harness;

    // Part A: Directed feature battery.
    runDirectedTests(harness);

    // Part B1: 25 deterministic randomized single-node UB-free C programs.
    for (std::uint32_t seed = 1000; seed < 1025; ++seed) {
      RandomProgramGenerator gen(seed);
      auto [source, expected] = gen.generateSingleNode();
      harness.runCase("random_single_" + std::to_string(seed), source, expected,
                      1, {}, 500000);
    }

    // Part B2: 5 deterministic randomized 2-node remote programs (void remote +
    // deferred scalar futures + 36-word aggregates + 0:0 == 0 invariant).
    for (std::uint32_t seed = 2000; seed < 2005; ++seed) {
      auto [source, expected] = generateTwoNodeRemote(seed);
      harness.runCase(
          "random_remote_" + std::to_string(seed), source, expected, 2,
          {MemoryCheck{0, 0, nil(), "2-node void remote leaves 0:0 == 0"}},
          2000000);
    }

    if (harness.failedCount() > 0) {
      std::cerr << "FAIL: compiler C differential suite ("
                << harness.failedCount() << " failed, "
                << harness.passedCount() << " passed)\n";
      return 1;
    }
    std::cout << "PASS: compiler C differential suite ("
              << harness.passedCount() << " programs matched exact 32-bit C++ "
              << "oracles across " << harness.totalEvents()
              << " golden events)\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "DIFFERENTIAL HARNESS ERROR: " << error.what() << '\n';
    return 2;
  }
}
