#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace jmachine {
namespace sim {

class SparseMemory {
 public:
  static constexpr std::uint32_t kAddressMask = 0x000f'ffffu;
  static constexpr std::uint64_t kWordMask = 0x0000'000f'ffff'ffffull;
  static constexpr unsigned kPageShift = 8;
  static constexpr std::size_t kPageWords = std::size_t{1} << kPageShift;
  static constexpr std::uint32_t kPageMask = kPageWords - 1u;
  static constexpr std::size_t kNumPages = (std::size_t{1} << 20) / kPageWords;

  using Page = std::array<std::uint64_t, kPageWords>;

  explicit SparseMemory(std::size_t nodeCount) : perNode_(nodeCount) {}

  void clear() {
    commonPages_.fill(nullptr);
    pageHasDivergedNode_.reset();
    for (auto& table : perNode_) {
      table.fill(nullptr);
    }
  }

  std::size_t nodeCount() const { return perNode_.size(); }

  std::uint64_t read(std::size_t node, std::uint32_t address) const {
    const std::uint32_t masked = address & kAddressMask;
    const auto& entry = perNode_[node][masked >> kPageShift];
    return entry ? (*entry)[masked & kPageMask] : 0ull;
  }

  void write(std::size_t node, std::uint32_t address, std::uint64_t value) {
    const std::uint32_t masked = address & kAddressMask;
    const std::uint64_t maskedValue = value & kWordMask;
    const std::uint32_t pageIndex = masked >> kPageShift;
    const std::uint32_t offset = masked & kPageMask;
    auto& entry = perNode_[node][pageIndex];
    if (!entry) {
      if (maskedValue == 0ull) return;
      entry = std::make_shared<Page>();
      entry->fill(0ull);
      pageHasDivergedNode_.set(pageIndex);
    } else if (entry.use_count() > 1) {
      if ((*entry)[offset] == maskedValue) return;
      entry = std::make_shared<Page>(*entry);
      pageHasDivergedNode_.set(pageIndex);
    }
    (*entry)[offset] = maskedValue;
  }

  void writeCommon(std::uint32_t address, std::uint64_t value) {
    const std::uint32_t masked = address & kAddressMask;
    const std::uint64_t maskedValue = value & kWordMask;
    const std::uint32_t pageIndex = masked >> kPageShift;
    const std::uint32_t offset = masked & kPageMask;
    auto& common = commonPages_[pageIndex];
    if (!common) {
      if (maskedValue == 0ull && !pageHasDivergedNode_.test(pageIndex)) return;
      common = std::make_shared<Page>();
      common->fill(0ull);
      (*common)[offset] = maskedValue;
      for (auto& table : perNode_) {
        auto& entry = table[pageIndex];
        if (!entry) {
          entry = common;
        } else {
          (*entry)[offset] = maskedValue;
        }
      }
      return;
    }
    (*common)[offset] = maskedValue;
    if (pageHasDivergedNode_.test(pageIndex)) {
      // Wildcard rows are ordered image writes and therefore replace an
      // earlier node override at the same address if present.
      for (auto& table : perNode_) {
        auto& entry = table[pageIndex];
        if (entry != common) {
          if (!entry) {
            entry = common;
          } else {
            (*entry)[offset] = maskedValue;
          }
        }
      }
    }
  }

  std::size_t commonWords() const {
    std::size_t total = 0;
    for (const auto& page : commonPages_) {
      if (!page) continue;
      for (std::uint64_t word : *page) {
        if (word != 0ull) ++total;
      }
    }
    return total;
  }

  std::size_t overrideWords() const {
    std::size_t total = 0;
    for (std::size_t pageIndex = 0; pageIndex < kNumPages; ++pageIndex) {
      if (!pageHasDivergedNode_.test(pageIndex)) continue;
      const auto& common = commonPages_[pageIndex];
      for (const auto& table : perNode_) {
        const auto& page = table[pageIndex];
        if (!page || page == common) continue;
        for (std::size_t offset = 0; offset < kPageWords; ++offset) {
          const std::uint64_t baseVal = common ? (*common)[offset] : 0ull;
          if ((*page)[offset] != baseVal) ++total;
        }
      }
    }
    return total;
  }

 private:
  std::array<std::shared_ptr<Page>, kNumPages> commonPages_{};
  std::bitset<kNumPages> pageHasDivergedNode_{};
  std::vector<std::array<std::shared_ptr<Page>, kNumPages>> perNode_;
};

}  // namespace sim
}  // namespace jmachine
