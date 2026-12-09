#include <verilated.h>
#include "Vj_machine_verilator_top.h"
#include "image_io.hpp"

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using jmachine::image_io::Expectation;
using jmachine::image_io::Location;
using jmachine::image_io::allMatch;
using jmachine::image_io::kWordMask;
using jmachine::image_io::loadImage;
using jmachine::image_io::parseExpectation;
using jmachine::image_io::parseLocation;
using jmachine::image_io::parseUnsigned;

constexpr std::size_t kNodes = 2;

struct Simulator {
  Vj_machine_verilator_top top;

  void halfCycle(bool clock) {
    top.clk = clock;
    top.eval();
  }

  void cycle() {
    halfCycle(false);
    halfCycle(true);
  }

  void write(std::size_t node, std::uint32_t address, std::uint64_t value) {
    top.debug_node = static_cast<unsigned>(node);
    top.debug_address = address;
    top.debug_wdata = value;
    top.debug_write = 1;
    cycle();
    top.debug_write = 0;
  }

  std::uint64_t read(std::size_t node, std::uint32_t address) {
    top.debug_node = static_cast<unsigned>(node);
    top.debug_address = address;
    top.eval();
    return top.debug_rdata & kWordMask;
  }

  std::uint64_t read(Location location) {
    return read(location.node, location.address);
  }
};

void printUsage(const char* program) {
  std::cerr << "usage: " << program
            << " --image FILE [--cycles N] [--status NODE]"
               " [--peek NODE:HEX_ADDRESS]"
               " [--stop-when NODE:HEX_ADDRESS:HEX_WORD]"
               " [--expect NODE:HEX_ADDRESS:HEX_WORD]\n";
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Verilated::commandArgs(argc, argv);
    std::string imagePath;
    std::uint64_t cycles = 10000;
    std::vector<std::size_t> statusNodes;
    std::vector<Location> peeks;
    std::vector<Expectation> stopConditions;
    std::vector<Expectation> expectations;
    for (int index = 1; index < argc; ++index) {
      const std::string argument = argv[index];
      if (argument == "--image" && index + 1 < argc) {
        imagePath = argv[++index];
      } else if (argument == "--cycles" && index + 1 < argc) {
        cycles = parseUnsigned(argv[++index], 0, "cycle count");
      } else if (argument == "--status" && index + 1 < argc) {
        const std::uint64_t node = parseUnsigned(argv[++index], 0, "status node");
        if (node >= kNodes) throw std::runtime_error("status node out of range");
        statusNodes.push_back(static_cast<std::size_t>(node));
      } else if (argument == "--peek" && index + 1 < argc) {
        peeks.push_back(parseLocation(argv[++index], kNodes, "peek"));
      } else if (argument == "--stop-when" && index + 1 < argc) {
        stopConditions.push_back(parseExpectation(argv[++index], kNodes, "stop-when"));
      } else if (argument == "--expect" && index + 1 < argc) {
        expectations.push_back(parseExpectation(argv[++index], kNodes, "expectation"));
      } else if (argument == "-h" || argument == "--help") {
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

    Simulator simulator;
    simulator.top.reset = 1;
    simulator.top.run_enable = 0;
    simulator.top.external_interrupt = 0;
    simulator.top.dram_error_inject = 0;
    simulator.top.dram_error_address = 0;
    simulator.top.debug_write = 0;
    simulator.cycle();
    loadImage(
        imagePath, kNodes,
        [&](std::uint32_t address, std::uint64_t value) {
          for (std::size_t node = 0; node < kNodes; ++node) {
            simulator.write(node, address, value);
          }
        },
        [&](std::size_t node, std::uint32_t address, std::uint64_t value) {
          simulator.write(node, address, value);
        });
    simulator.top.reset = 0;
    simulator.top.run_enable = 1;

    std::uint64_t executedCycles = 0;
    bool stopped = false;
    const auto reader = [&](std::size_t node, std::uint32_t address) {
      return simulator.read(node, address);
    };
    while (executedCycles < cycles) {
      simulator.cycle();
      ++executedCycles;
      if (simulator.top.node0_catastrophe || simulator.top.node1_catastrophe) {
        break;
      }
      if (!stopConditions.empty() && allMatch(stopConditions, reader)) {
        stopped = true;
        break;
      }
    }
    simulator.top.run_enable = 0;
    simulator.top.eval();

    std::cout << "cycles=" << executedCycles;
    for (std::size_t node = 0; node < kNodes; ++node) {
      if (!statusNodes.empty()
          && std::find(statusNodes.begin(), statusNodes.end(), node)
              == statusNodes.end()) {
        continue;
      }
      const std::uint64_t retired = node == 0 ? simulator.top.node0_retired
                                               : simulator.top.node1_retired;
      const unsigned fault = node == 0 ? simulator.top.node0_last_fault
                                        : simulator.top.node1_last_fault;
      const unsigned catastrophe = node == 0 ? simulator.top.node0_catastrophe
                                              : simulator.top.node1_catastrophe;
      const std::uint64_t ip = node == 0 ? simulator.top.node0_ip
                                         : simulator.top.node1_ip;
      const unsigned background = node == 0 ? simulator.top.node0_background
                                             : simulator.top.node1_background;
      const unsigned priority = node == 0 ? simulator.top.node0_priority
                                           : simulator.top.node1_priority;
      const unsigned pending = node == 0 ? simulator.top.node0_queue_pending
                                          : simulator.top.node1_queue_pending;
      std::cout << " node" << node << "_retired=" << std::dec << retired
                << " fault=0x" << std::hex << fault
                << " catastrophe=" << std::dec << catastrophe
                << " ip=0x" << std::hex << ip
                << " background=" << std::dec << background
                << " priority=" << priority
                << " pending=0x" << std::hex << pending;
    }
    std::cout << '\n';
    for (const Location& location : peeks) {
      std::cout << "peek node=" << std::dec << location.node << " address=0x"
                << std::hex << std::setw(5) << std::setfill('0') << location.address
                << " value=0x" << std::setw(9) << simulator.read(location) << '\n';
    }
    bool failed = simulator.top.node0_catastrophe != 0
               || simulator.top.node1_catastrophe != 0;
    if (!stopConditions.empty() && !stopped) {
      std::cerr << "STOP CONDITION NOT REACHED within " << std::dec << cycles
                << " cycles\n";
      failed = true;
    }
    for (const Expectation& expectation : expectations) {
      const std::uint64_t actual = simulator.read(expectation.location);
      if (actual != expectation.value) {
        std::cerr << "EXPECTATION FAIL node=" << std::dec << expectation.location.node
                  << " address=0x" << std::hex << expectation.location.address
                  << " expected=0x" << expectation.value
                  << " actual=0x" << actual << '\n';
        failed = true;
      }
    }
    simulator.top.final();
    return failed ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "mdp-verilator: " << error.what() << '\n';
    return 2;
  }
}
