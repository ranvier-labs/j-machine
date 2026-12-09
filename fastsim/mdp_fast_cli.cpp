#include "image_io.hpp"
#include "mdp_fast.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace jmachine::fastsim;
using jmachine::image_io::Expectation;
using jmachine::image_io::Location;
using jmachine::image_io::allMatch;
using jmachine::image_io::loadImage;
using jmachine::image_io::parseExpectation;
using jmachine::image_io::parseLocation;
using jmachine::image_io::parseUnsigned;

void printUsage(const char* program) {
  std::cerr << "usage: " << program
            << " --image PATH [--nodes N] [--events N]"
               " [--threads N] [--quantum N]"
               " [--status NODE]"
               " [--peek NODE:HEX_ADDR]"
               " [--stop-when NODE:HEX_ADDR:HEX_WORD]"
               " [--expect NODE:HEX_ADDR:HEX_WORD]"
               " [--stats]\n"
               "image rows are: NODE|* HEX_ADDRESS HEX_36_BIT_WORD\n";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::size_t nodes = 1;
    std::uint64_t events = 100000;
    std::size_t threads = 1;
    std::size_t quantum = 64;
    std::string imagePath;
    std::vector<std::string> peekArgs;
    std::vector<std::string> stopArgs;
    std::vector<std::string> expectArgs;
    std::vector<std::string> statusArgs;
    bool printStats = false;

    for (int index = 1; index < argc; ++index) {
      const std::string argument = argv[index];
      if (argument == "--nodes" && index + 1 < argc) {
        nodes = static_cast<std::size_t>(
            parseUnsigned(argv[++index], 0, "node count"));
      } else if (argument == "--events" && index + 1 < argc) {
        events = parseUnsigned(argv[++index], 0, "event count");
      } else if (argument == "--threads" && index + 1 < argc) {
        threads = static_cast<std::size_t>(
            parseUnsigned(argv[++index], 0, "thread count"));
      } else if (argument == "--quantum" && index + 1 < argc) {
        quantum = static_cast<std::size_t>(
            parseUnsigned(argv[++index], 0, "quantum"));
      } else if (argument == "--image" && index + 1 < argc) {
        imagePath = argv[++index];
      } else if (argument == "--peek" && index + 1 < argc) {
        peekArgs.push_back(argv[++index]);
      } else if (argument == "--status" && index + 1 < argc) {
        statusArgs.push_back(argv[++index]);
      } else if (argument == "--stop-when" && index + 1 < argc) {
        stopArgs.push_back(argv[++index]);
      } else if (argument == "--expect" && index + 1 < argc) {
        expectArgs.push_back(argv[++index]);
      } else if (argument == "--stats") {
        printStats = true;
      } else if (argument == "--help" || argument == "-h") {
        printUsage(argv[0]);
        return 0;
      } else {
        printUsage(argv[0]);
        return 2;
      }
    }
    if (imagePath.empty()) {
      printUsage(argv[0]);
      return 2;
    }

    std::vector<Location> peeks;
    peeks.reserve(peekArgs.size());
    for (const std::string& arg : peekArgs) {
      peeks.push_back(parseLocation(arg, nodes, "peek"));
    }
    std::vector<Expectation> stopConditions;
    stopConditions.reserve(stopArgs.size());
    for (const std::string& arg : stopArgs) {
      stopConditions.push_back(parseExpectation(arg, nodes, "stop-when"));
    }
    std::vector<Expectation> expectations;
    expectations.reserve(expectArgs.size());
    for (const std::string& arg : expectArgs) {
      expectations.push_back(parseExpectation(arg, nodes, "expectation"));
    }
    std::vector<std::size_t> statusNodes;
    statusNodes.reserve(statusArgs.size());
    for (const std::string& arg : statusArgs) {
      const std::uint64_t node = parseUnsigned(arg, 0, "status node");
      if (node >= nodes) throw std::runtime_error("status node out of range");
      statusNodes.push_back(static_cast<std::size_t>(node));
    }

    FastMachine machine(nodes, threads, quantum);
    loadImage(
        imagePath, nodes,
        [&](std::uint32_t addr, std::uint64_t val) {
          machine.writeCommonWord(addr, val);
        },
        [&](std::size_t node, std::uint32_t addr, std::uint64_t val) {
          machine.loaderWrite(node, addr, val);
        });

    const auto startTime = std::chrono::steady_clock::now();
    bool stopped = false;
    if (stopConditions.empty()) {
      machine.run(events);
    } else {
      const auto reader = [&](std::size_t node, std::uint32_t addr) {
        return machine.readMemory(node, addr);
      };
      stopped = machine.runUntil(
          events, [&]() { return allMatch(stopConditions, reader); });
    }
    const auto endTime = std::chrono::steady_clock::now();
    const double wallMs =
        std::chrono::duration<double, std::milli>(endTime - startTime).count();

    bool anyCatastrophe = false;
    for (std::size_t node = 0; node < machine.nodeCount(); ++node) {
      const NodeView state = machine.view(node);
      anyCatastrophe |= state.catastrophe;
      if (!statusNodes.empty()
          && std::find(statusNodes.begin(), statusNodes.end(), node)
              == statusNodes.end()) {
        continue;
      }
      std::cout << "node=" << std::dec << node << " nnr=" << state.nodeNumber
                << " retired=" << state.retiredInstructions << " ip=0x"
                << std::hex << std::setw(9) << std::setfill('0') << state.ip
                << " fault=0x" << std::setw(2) << unsigned(state.lastFault)
                << " catastrophe=" << std::dec << state.catastrophe
                << " sleeping=" << state.sleeping
                << " q0=" << state.queuePending[0]
                << " q1=" << state.queuePending[1];
      for (std::size_t reg = 0; reg < state.registers.size(); ++reg) {
        std::cout << " r" << reg << "=0x" << std::hex << std::setw(9)
                  << state.registers[reg];
      }
      for (std::size_t reg = 0; reg < state.addresses.size(); ++reg) {
        std::cout << " a" << reg << "=0x" << std::hex << std::setw(9)
                  << state.addresses[reg];
      }
      std::cout << '\n';
    }
    for (const Location& peek : peeks) {
      std::cout << "peek node=" << std::dec << peek.node << " address=0x"
                << std::hex << std::setw(5) << std::setfill('0') << peek.address
                << " value=0x" << std::setw(9)
                << machine.readMemory(peek.node, peek.address) << '\n';
    }
    if (printStats) {
      const RunStats s = machine.stats();
      const double wallSec = wallMs / 1000.0;
      const double mips =
          (wallSec > 0.0) ? (static_cast<double>(s.retiredInstructions) / 1e6 / wallSec)
                          : 0.0;
      std::cout << std::dec << std::fixed << std::setprecision(3)
                << "stats retired=" << s.retiredInstructions
                << " events=" << s.totalEvents
                << " wall_ms=" << wallMs
                << " mips=" << mips
                << " epochs=" << s.activeEpochs
                << " sleeping_skips=" << s.sleepingNodeSkips
                << " messages=" << s.messagesDelivered
                << " decoded_pages=" << s.decodedPageBuilds
                << " page_invalidations=" << s.decodedPageInvalidations
                << " threads=" << machine.threadCount()
                << " quantum=" << machine.quantum() << '\n';
    }

    bool failed = anyCatastrophe;
    if (!stopConditions.empty() && !stopped) {
      std::cerr << "STOP CONDITION NOT REACHED within " << std::dec << events
                << " events\n";
      failed = true;
    }
    for (const Expectation& expectation : expectations) {
      const std::uint64_t actual = machine.readMemory(
          expectation.location.node, expectation.location.address);
      if (actual != expectation.value) {
        std::cerr << "EXPECTATION FAIL node=" << std::dec
                  << expectation.location.node << " address=0x" << std::hex
                  << expectation.location.address << " expected=0x"
                  << expectation.value << " actual=0x" << actual << '\n';
        failed = true;
      }
    }
    return failed ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "mdp-fast: " << error.what() << '\n';
    return 2;
  }
}
