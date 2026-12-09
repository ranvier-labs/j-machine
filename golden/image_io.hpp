#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace jmachine {
namespace image_io {

constexpr std::uint32_t kAddressMask = 0x000f'ffffu;
constexpr std::uint64_t kWordMask = 0x0000'000f'ffff'ffffull;

struct Location {
  std::size_t node = 0;
  std::uint32_t address = 0;
};

struct Expectation {
  Location location;
  std::uint64_t value = 0;
};

inline std::uint64_t parseUnsigned(const std::string& text, int base,
                                   const char* description) {
  if (text.empty() || text.front() == '-') {
    throw std::runtime_error(std::string("invalid ") + description + ": " + text);
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long long value = std::strtoull(text.c_str(), &end, base);
  if (errno != 0 || end == text.c_str() || *end != '\0') {
    throw std::runtime_error(std::string("invalid ") + description + ": " + text);
  }
  return value;
}

inline Location parseLocation(const std::string& text, std::size_t nodeCount,
                              const char* description = "location") {
  const std::size_t separator = text.find(':');
  if (separator == std::string::npos || separator == 0
      || separator + 1 == text.size()) {
    throw std::runtime_error(std::string("invalid ") + description
                             + "; expected NODE:HEX_ADDRESS: " + text);
  }
  const std::uint64_t node = parseUnsigned(text.substr(0, separator), 0, "node");
  const std::uint64_t address = parseUnsigned(
      text.substr(separator + 1), 16, "address");
  if (node >= nodeCount || address > kAddressMask) {
    throw std::runtime_error(std::string(description) + " out of range: " + text);
  }
  return Location{static_cast<std::size_t>(node),
                  static_cast<std::uint32_t>(address)};
}

inline Expectation parseExpectation(const std::string& text,
                                    std::size_t nodeCount,
                                    const char* description = "expectation") {
  const std::size_t separator = text.rfind(':');
  if (separator == std::string::npos || separator + 1 == text.size()) {
    throw std::runtime_error(std::string("invalid ") + description
                             + "; expected NODE:HEX_ADDRESS:HEX_WORD: " + text);
  }
  const Location location = parseLocation(text.substr(0, separator), nodeCount,
                                          description);
  const std::uint64_t value = parseUnsigned(
      text.substr(separator + 1), 16, "word");
  if (value > kWordMask) {
    throw std::runtime_error(std::string(description) + " word out of range: " + text);
  }
  return Expectation{location, value};
}

template <typename CommonWriter, typename NodeWriter>
void loadImage(const std::string& path, std::size_t nodeCount,
               CommonWriter&& writeCommon, NodeWriter&& writeNode) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("cannot open image: " + path);
  std::string line;
  std::uint64_t lineNumber = 0;
  while (std::getline(input, line)) {
    ++lineNumber;
    const std::size_t comment = line.find('#');
    if (comment != std::string::npos) line.erase(comment);
    std::istringstream fields(line);
    std::string nodeText;
    std::string addressText;
    std::string wordText;
    if (!(fields >> nodeText)) continue;
    if (!(fields >> addressText >> wordText)) {
      throw std::runtime_error(path + ":" + std::to_string(lineNumber)
                               + ": expected NODE ADDRESS WORD");
    }
    std::string extra;
    if (fields >> extra) {
      throw std::runtime_error(path + ":" + std::to_string(lineNumber)
                               + ": trailing field " + extra);
    }
    const std::uint64_t address = parseUnsigned(addressText, 16, "image address");
    const std::uint64_t value = parseUnsigned(wordText, 16, "image word");
    if (address > kAddressMask || value > kWordMask) {
      throw std::runtime_error(path + ":" + std::to_string(lineNumber)
                               + ": architectural value out of range");
    }
    if (nodeText == "*") {
      writeCommon(static_cast<std::uint32_t>(address), value);
      continue;
    }
    const std::uint64_t node = parseUnsigned(nodeText, 0, "image node");
    if (node >= nodeCount) {
      throw std::runtime_error(path + ":" + std::to_string(lineNumber)
                               + ": image node out of range");
    }
    writeNode(static_cast<std::size_t>(node),
              static_cast<std::uint32_t>(address), value);
  }
}

template <typename Reader>
bool allMatch(const std::vector<Expectation>& conditions, Reader&& readWord) {
  for (const Expectation& condition : conditions) {
    if (readWord(condition.location.node, condition.location.address)
        != condition.value) {
      return false;
    }
  }
  return true;
}

}  // namespace image_io
}  // namespace jmachine
