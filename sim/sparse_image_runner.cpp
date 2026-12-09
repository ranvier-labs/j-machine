#include <verilated.h>
#include "Vj_machine_verilator_sparse_top.h"
#include "image_io.hpp"
#include "sparse_memory.hpp"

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
using jmachine::image_io::loadImage;
using jmachine::image_io::parseExpectation;
using jmachine::image_io::parseLocation;
using jmachine::image_io::parseUnsigned;
using jmachine::sim::SparseMemory;

#ifndef J_MACHINE_SIM_NODES
#define J_MACHINE_SIM_NODES 512
#endif
constexpr std::size_t kNodes = J_MACHINE_SIM_NODES;
static_assert(kNodes > 0, "the sparse runner requires at least one node");

SparseMemory memory(kNodes);

struct Simulator {
  Vj_machine_verilator_sparse_top top;

  void halfCycle(bool clock) {
    top.clk = clock;
    top.eval();
  }

  void cycle() {
    halfCycle(false);
    halfCycle(true);
  }

  void select(std::size_t node) {
    top.debug_node = static_cast<unsigned>(node);
    top.eval();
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

extern "C" unsigned long long mdp_sparse_memory_read(
    unsigned int node, unsigned int address) {
  return memory.read(node, address);
}

extern "C" void mdp_sparse_memory_write(
    unsigned int node, unsigned int address, unsigned long long value) {
  memory.write(node, address, value);
}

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

    loadImage(
        imagePath, kNodes,
        [](std::uint32_t address, std::uint64_t value) {
          memory.writeCommon(address, value);
        },
        [](std::size_t node, std::uint32_t address, std::uint64_t value) {
          memory.write(node, address, value);
        });
    Simulator simulator;
    simulator.top.reset = 1;
    simulator.top.run_enable = 0;
    simulator.top.debug_node = 0;
    simulator.cycle();
    simulator.top.reset = 0;
    simulator.top.run_enable = 1;
    std::uint64_t executedCycles = 0;
    bool stopped = false;
    const auto reader = [](std::size_t node, std::uint32_t address) {
      return memory.read(node, address);
    };
    while (executedCycles < cycles) {
      simulator.cycle();
      ++executedCycles;
      if (simulator.top.any_catastrophe) {
        std::cerr << "CATASTROPHE at cycle " << std::dec << executedCycles << '\n';
        for (std::size_t node = 0; node < kNodes; ++node) {
          simulator.select(node);
          if (simulator.top.debug_catastrophe) {
            std::cerr << "  offending node=" << std::dec << node
                      << " nnr=" << simulator.top.debug_node_number
                      << " last_fault=0x" << std::hex
                      << unsigned(simulator.top.debug_last_fault)
                      << " ip=0x" << simulator.top.debug_ip
                      << " retired=" << std::dec << simulator.top.debug_retired
                      << '\n';
          }
        }
        break;
      }
      if (!stopConditions.empty() && allMatch(stopConditions, reader)) {
        stopped = true;
        break;
      }
    }
    simulator.top.run_enable = 0;
    simulator.top.eval();

    std::cout << "cycles=" << executedCycles
              << " max_cycles=" << cycles
              << " stopped=" << std::dec << unsigned(stopped)
              << " common_words=" << memory.commonWords()
              << " override_words=" << memory.overrideWords() << '\n';
    for (const std::size_t node : statusNodes) {
      simulator.select(node);
      std::cout << "node=" << std::dec << node
                << " nnr=" << std::dec << simulator.top.debug_node_number
                << " retired=" << simulator.top.debug_retired
                << " fault=0x" << std::hex << unsigned(simulator.top.debug_last_fault)
                << " catastrophe=" << std::dec
                << unsigned(simulator.top.debug_catastrophe)
                << " ip=0x" << std::hex << simulator.top.debug_ip
                << " r0=0x" << simulator.top.debug_r0
                << " background=" << std::dec
                << unsigned(simulator.top.debug_background)
                << " priority=" << unsigned(simulator.top.debug_priority)
                << " pending=0x" << std::hex
                << unsigned(simulator.top.debug_queue_pending) << '\n';
    }
    for (const Location& location : peeks) {
      std::cout << "peek node=" << std::dec << location.node
                << " address=0x" << std::hex
                << std::setw(5) << std::setfill('0') << location.address
                << " value=0x" << std::setw(9)
                << memory.read(location.node, location.address) << '\n';
    }

    bool failed = simulator.top.any_catastrophe != 0;
    if (!stopConditions.empty() && !stopped) {
      std::cerr << "STOP CONDITION NOT REACHED within " << std::dec << cycles
                << " cycles\n";
      failed = true;
    }
    for (const Expectation& expectation : expectations) {
      const std::uint64_t actual
          = memory.read(expectation.location.node, expectation.location.address);
      if (actual != expectation.value) {
        std::cerr << "EXPECTATION FAIL node=" << std::dec
                  << expectation.location.node
                  << " address=0x" << std::hex << expectation.location.address
                  << " expected=0x" << expectation.value
                  << " actual=0x" << actual << '\n';
        failed = true;
      }
    }
    simulator.top.final();
    return failed ? 1 : 0;
  } catch (const std::exception& error) {
    std::cerr << "mdp-verilator-" << kNodes << ": " << error.what() << '\n';
    return 2;
  }
}
