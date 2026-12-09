#include "mdp_fast.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace jmachine {
namespace fastsim {
namespace {

constexpr std::size_t kContexts = 3;
constexpr std::size_t kPriorities = 2;
constexpr std::size_t kBackground = 2;
constexpr std::size_t kMemoryWords = std::size_t{1} << 20;
constexpr std::size_t kMemoryPageWords = 256;
constexpr std::size_t kMemoryPages = kMemoryWords / kMemoryPageWords;
constexpr std::size_t kNnrTableSize = 65536;
constexpr std::size_t kNoNode = static_cast<std::size_t>(-1);
constexpr Word kIntTagBits = Word{static_cast<std::uint8_t>(Tag::Int)} << 32;

constexpr std::uint8_t kFlagSelfBranchHalt = 1u << 0;

enum Op0Kind : std::uint8_t {
  kOp0RegisterMode = 0,
  kOp0DataReg = 1,
  kOp0AddrReg = 2,
  kOp0Const = 3,
  kOp0Imm = 4,
  kOp0MemReg = 5,
  kOp0MemImm = 6,
};

constexpr bool bit(std::uint32_t value, unsigned index) {
  return ((value >> index) & 1u) != 0;
}

constexpr std::uint32_t base(Word value) {
  return (data(value) >> 10) & kAddressMask;
}

constexpr std::uint16_t length(Word value) {
  return data(value) & 0x3ffu;
}

constexpr bool unchecked(Word ip) { return bit(data(ip), 31); }
constexpr bool faultMode(Word ip) { return bit(data(ip), 30); }
constexpr bool phase(Word ip) { return bit(data(ip), 9); }
constexpr bool absoluteA0(Word ip) { return bit(data(ip), 8); }

constexpr bool instructionWord(Word value) {
  return ((value >> 34) & 3u) == 3u;
}

constexpr Instruction highInstruction(Word value) {
  return static_cast<Instruction>((((value >> 32) & 3u) << 15)
                                | ((value >> 17) & 0x7fffu));
}

constexpr Instruction lowInstruction(Word value) {
  return static_cast<Instruction>(value & 0x1ffffu);
}

constexpr std::uint32_t priorityMap(std::uint32_t addressValue,
                                    bool priority) {
  addressValue &= kAddressMask;
  if (addressValue < 0x40u) addressValue ^= std::uint32_t{priority} << 5;
  return addressValue;
}

constexpr std::uint32_t align4(std::uint32_t value) {
  return (value + 3u) & ~3u;
}

constexpr std::uint32_t queueCapacity(Word qbmWord) {
  const std::uint32_t raw = std::uint32_t{length(qbmWord)} + 1u;
  return raw > 1020u ? 1020u : raw;
}

constexpr bool isRomAddress(std::uint32_t addressValue) {
  return addressValue >= 0x1000u && addressValue <= 0x1fffu;
}

constexpr Word updateAddressFields(Word original, std::uint32_t newBase,
                                   std::uint16_t newLength) {
  const std::uint32_t preserved = data(original) & 0xc000'0000u;
  return word(tag(original), preserved | ((newBase & kAddressMask) << 10)
                                  | (newLength & 0x3ffu));
}

constexpr std::int32_t signExtend(std::uint32_t value, unsigned bits) {
  const std::uint32_t sign = std::uint32_t{1} << (bits - 1);
  return static_cast<std::int32_t>((value ^ sign) - sign);
}

constexpr Fault typeFaultFor(Word value) {
  switch (tag(value)) {
    case Tag::CFuture: return Fault::CFuture;
    case Tag::Future: return Fault::Future;
    case Tag::Tag8: return Fault::Tag8;
    case Tag::Tag9: return Fault::Tag9;
    case Tag::TagA: return Fault::TagA;
    case Tag::TagB: return Fault::TagB;
    default: return Fault::Type;
  }
}

constexpr std::uint32_t arithmeticShift(std::uint32_t value,
                                        std::int32_t amount) {
  if (amount >= 32) return 0u;
  if (amount <= -32) {
    return (value & 0x8000'0000u) ? 0xffff'ffffu : 0u;
  }
  if (amount < 0) {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(value)
                                     >> -amount);
  }
  return value << amount;
}

constexpr std::uint32_t logicalShift(std::uint32_t value,
                                     std::int32_t amount) {
  if (amount >= 32 || amount <= -32) return 0u;
  if (amount < 0) return value >> -amount;
  return value << amount;
}

constexpr std::uint32_t rotateLeft(std::uint32_t value,
                                   std::uint32_t amount) {
  amount &= 31u;
  if (amount == 0) return value;
  return (value << amount) | (value >> (32u - amount));
}

inline std::uint32_t findFirstBit(std::uint32_t value) {
  const bool sign = bit(value, 31);
  for (int index = 30; index >= 0; --index) {
    if (bit(value, static_cast<unsigned>(index)) != sign) {
      return static_cast<std::uint32_t>(30 - index);
    }
  }
  return 31u;
}

constexpr bool addOverflow(std::uint32_t left, std::uint32_t right,
                           std::uint32_t result) {
  return bit(left, 31) == bit(right, 31) && bit(result, 31) != bit(left, 31);
}

constexpr Word incrementIp(Word value) {
  std::uint32_t d = data(value);
  if (!bit(d, 9)) {
    d |= 1u << 9;
  } else {
    d = (d & ~((kAddressMask << 10) | (1u << 9)))
      | (((base(value) + 1u) & kAddressMask) << 10);
  }
  return word(tag(value), d);
}

constexpr Word branchIp(Word oldIp, std::uint32_t instructionWordOffset,
                        std::int32_t displacement) {
  return instructionPointer(unchecked(oldIp), faultMode(oldIp),
                            (instructionWordOffset + 1u
                             + static_cast<std::uint32_t>(displacement))
                                & kAddressMask,
                            false, absoluteA0(oldIp));
}

struct DecodedSlot {
  Word constVal = nil();
  Instruction raw = 0;
  std::uint8_t opcode = 0;
  std::uint8_t op2 = 0;
  std::uint8_t op1 = 0;
  std::uint8_t op0 = 0;
  std::uint8_t op0Kind = kOp0DataReg;
  std::uint8_t op0Reg = 0;
  std::uint8_t op0AddrReg = 0;
  std::uint8_t memImmOffset = 0;
  std::uint8_t flags = 0;
};

struct DecodedWord {
  bool isInstruction = false;
  DecodedSlot slots[2]{};
};

struct DecodedPage {
  std::array<DecodedWord, kMemoryPageWords> words{};
};

void decodeSlot(Instruction insn, DecodedSlot& out) {
  out.raw = insn;
  out.opcode = static_cast<std::uint8_t>((insn >> 11) & 0x3fu);
  out.op2 = static_cast<std::uint8_t>((insn >> 9) & 3u);
  out.op1 = static_cast<std::uint8_t>((insn >> 7) & 3u);
  out.op0 = static_cast<std::uint8_t>(insn & 0x7fu);
  out.flags = 0;
  out.constVal = nil();
  out.op0Reg = 0;
  out.op0AddrReg = out.op0 & 3u;
  out.memImmOffset = 0;

  const Opcode op = static_cast<Opcode>(out.opcode);
  if (op == Opcode::ReadR || op == Opcode::WriteR || op == Opcode::LoadIpR) {
    out.op0Kind = kOp0RegisterMode;
    return;
  }

  std::uint8_t extension = 0;
  switch (op) {
    case Opcode::Read:
    case Opcode::ReadTag:
    case Opcode::FindFirstBit:
    case Opcode::Not:
    case Opcode::Negate:
    case Opcode::Send:
    case Opcode::SendEnd:
      extension = out.op1;
      break;
    case Opcode::Write:
    case Opcode::LoadIp:
    case Opcode::Call:
    case Opcode::Branch:
    case Opcode::BranchNil:
    case Opcode::BranchNotNil:
    case Opcode::BranchFalse:
    case Opcode::BranchTrue:
    case Opcode::BranchZero:
    case Opcode::BranchNotZero:
      extension = out.op2;
      break;
    default:
      break;
  }

  const std::uint8_t op0 = out.op0;
  if ((op0 >> 2) == 0) {
    out.op0Kind = kOp0DataReg;
    out.op0Reg = op0 & 3u;
  } else if ((op0 >> 2) == 1) {
    out.op0Kind = kOp0AddrReg;
    out.op0Reg = op0 & 3u;
  } else if (op0 >= 0x08u && op0 <= 0x0fu) {
    out.op0Kind = kOp0Const;
    switch (op0) {
      case 0x08: out.constVal = nil(); break;
      case 0x09: out.constVal = boolean(false); break;
      case 0x0a: out.constVal = boolean(true); break;
      case 0x0b: out.constVal = integer(0x8000'0000u); break;
      case 0x0c: out.constVal = integer(0x0000'00ffu); break;
      case 0x0d: out.constVal = integer(0x0000'03ffu); break;
      case 0x0e: out.constVal = integer(0x0000'ffffu); break;
      default: out.constVal = integer(0x000f'ffffu); break;
    }
  } else if ((op0 >> 4) == 1) {
    out.op0Kind = kOp0MemReg;
    out.op0Reg = (op0 >> 2) & 3u;
    out.op0AddrReg = op0 & 3u;
  } else if ((op0 >> 5) == 1) {
    out.op0Kind = kOp0Imm;
    const std::uint32_t rawImm = ((std::uint32_t{extension} & 3u) << 5)
                               | (op0 & 0x1fu);
    const std::int32_t imm7 = signExtend(rawImm, 7);
    out.constVal = integer(static_cast<std::uint32_t>(imm7));
    if (op == Opcode::Branch && imm7 == -1) {
      out.flags |= kFlagSelfBranchHalt;
    }
  } else {
    out.op0Kind = kOp0MemImm;
    out.memImmOffset = static_cast<std::uint8_t>(
        ((extension & 3u) << 4) | ((op0 >> 2) & 0xfu));
    out.op0AddrReg = op0 & 3u;
  }
}

struct MemoryPage {
  std::array<Word, kMemoryPageWords> words{};
  std::atomic<DecodedPage*> decoded{nullptr};

  MemoryPage() { words.fill(nil()); }
  explicit MemoryPage(const MemoryPage& other) : words(other.words), decoded(nullptr) {}
  ~MemoryPage() { delete decoded.load(std::memory_order_relaxed); }

  MemoryPage& operator=(const MemoryPage&) = delete;

  DecodedPage* getOrBuildDecoded(std::uint64_t& builds) {
    DecodedPage* dp = decoded.load(std::memory_order_acquire);
    if (__builtin_expect(dp != nullptr, 1)) return dp;
    auto* fresh = new DecodedPage();
    for (std::size_t i = 0; i < kMemoryPageWords; ++i) {
      const Word w = words[i];
      DecodedWord& dw = fresh->words[i];
      if (instructionWord(w)) {
        dw.isInstruction = true;
        decodeSlot(highInstruction(w), dw.slots[0]);
        decodeSlot(lowInstruction(w), dw.slots[1]);
        // Slot 1 is only a self-branch halt loop if slot 0 is a NOP.
        if ((dw.slots[1].flags & kFlagSelfBranchHalt) != 0
            && static_cast<Opcode>(dw.slots[0].opcode) != Opcode::Nop) {
          dw.slots[1].flags &= static_cast<std::uint8_t>(~kFlagSelfBranchHalt);
        }
      } else {
        dw.isInstruction = false;
      }
    }
    DecodedPage* expected = nullptr;
    if (decoded.compare_exchange_strong(expected, fresh,
                                        std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
      ++builds;
      return fresh;
    }
    delete fresh;
    return expected;
  }

  inline void invalidateDecoded(std::uint64_t& invalidations) {
    DecodedPage* old = decoded.load(std::memory_order_relaxed);
    if (__builtin_expect(old != nullptr, 0)) {
      decoded.store(nullptr, std::memory_order_relaxed);
      delete old;
      ++invalidations;
    }
  }
};

struct Context {
  std::array<Word, 4> r{};
  std::array<Word, 4> a{};
  Word ip = nil();
  Word fip = nil();
};

struct SendBuilder {
  bool active = false;
  std::uint16_t destination = 0;
  bool priority = false;
  std::vector<Word> words;
};

struct PendingSend {
  std::uint32_t senderNode = 0;
  std::uint16_t destination = 0;
  bool priority = false;
  std::uint8_t execContext = kBackground;
  bool execPriority = false;
  bool execBackground = true;
  Word instructionIp = nil();
  Instruction instruction = 0;
  Word op0Val = nil();
  Word rsVal = nil();
  std::vector<Word> words;
};

struct alignas(64) WorkerScratch {
  std::vector<PendingSend> outbox;
  std::vector<std::uint32_t> nnrChangedNodes;
  std::uint64_t eventsExecuted = 0;
  std::uint64_t decodedPageBuilds = 0;
  std::uint64_t decodedPageInvalidations = 0;
};

}  // namespace

struct FastMachine::Impl {
  struct Node {
    std::array<std::shared_ptr<MemoryPage>, kMemoryPages> pages{};
    std::array<MemoryPage*, kMemoryPages> rawPages{};
    std::array<std::uint8_t, kMemoryPages> isPrivate{};

    std::array<Context, kContexts> context{};
    std::array<std::array<Word, 4>, kPriorities> id{};
    std::array<Word, kPriorities> fir{};
    std::array<Word, kPriorities> fop0{};
    std::array<Word, kPriorities> fop1{};
    std::array<Word, kPriorities> qbm{};
    std::array<Word, kPriorities> qhl{};
    std::array<bool, kPriorities> queueAddressing{};
    std::array<bool, kPriorities> activeMessage{};
    Word tbm = nil();
    std::uint32_t nnr = 0;
    std::uint16_t committedNnr = 0;
    std::uint32_t mar = 0;
    bool priority = false;
    bool background = true;
    bool interruptMask = true;
    bool externalInterrupt = false;
    bool dramErrorEnabled = false;
    std::uint32_t dramErrorAddress = 0;
    Fault lastFault = Fault::Catastrophe;
    bool catastrophe = false;
    bool sleeping = false;
    bool inWorklist = false;
    bool replacementWay = false;
    std::uint64_t retired = 0;
    SendBuilder send;

    inline Word readMem(std::uint32_t addressValue) const {
      const MemoryPage* page = rawPages[addressValue >> 8];
      return page ? page->words[addressValue & 0xffu] : nil();
    }
  };

  struct FaultContext {
    std::size_t context = kBackground;
    bool priority = false;
    bool background = true;
    Instruction instruction = 0;
  };

  std::vector<Node> nodes;
  std::array<std::shared_ptr<MemoryPage>, kMemoryPages> commonPages_{};
  std::array<std::size_t, kNnrTableSize> nnrOwner_{};
  std::array<std::uint32_t, kNnrTableSize> nnrCount_{};

  std::vector<std::uint32_t> activeWorklist_;
  bool worklistUnsorted_ = false;

  std::size_t threadCount_ = 1;
  std::size_t quantum_ = 64;
  RunStats stats_{};

  // Persistent worker pool state (only spawned when threadCount_ > 1).
  std::vector<WorkerScratch> workerScratch_;
  std::vector<std::thread> workers_;
  std::mutex poolMutex_;
  std::condition_variable startCv_;
  std::condition_variable doneCv_;
  std::uint64_t epochGeneration_ = 0;
  std::size_t activeWorkerCount_ = 0;
  std::size_t currentEpochQuantum_ = 64;
  std::size_t remainingWorkers_ = 0;
  bool stopPool_ = false;

  Impl(std::size_t count, std::size_t threads, std::size_t quantum)
      : nodes(count), quantum_(quantum) {
    if (count == 0 || count > 65536) {
      throw std::invalid_argument("FastMachine requires 1..65536 nodes");
    }
    if (quantum == 0) {
      throw std::invalid_argument("FastMachine requires quantum >= 1");
    }
    if (threads == 0) {
      const unsigned hw = std::thread::hardware_concurrency();
      threadCount_ = hw > 0 ? static_cast<std::size_t>(hw) : 1u;
    } else {
      threadCount_ = threads;
    }
    workerScratch_.resize(threadCount_);
    for (auto& scratch : workerScratch_) {
      scratch.outbox.reserve(64);
      scratch.nnrChangedNodes.reserve(16);
    }
    if (threadCount_ > 1) {
      workers_.reserve(threadCount_ - 1);
      for (std::size_t id = 1; id < threadCount_; ++id) {
        workers_.emplace_back([this, id]() { workerLoop(id); });
      }
    }
    reset();
  }

  ~Impl() {
    if (!workers_.empty()) {
      {
        std::lock_guard<std::mutex> lock(poolMutex_);
        stopPool_ = true;
        ++epochGeneration_;
      }
      startCv_.notify_all();
      for (auto& worker : workers_) {
        if (worker.joinable()) worker.join();
      }
    }
  }

  void workerLoop(std::size_t workerId) {
    std::uint64_t localGen = 0;
    for (;;) {
      std::size_t totalWorkers = 0;
      std::size_t epochQuantum = 0;
      {
        std::unique_lock<std::mutex> lock(poolMutex_);
        startCv_.wait(lock, [&]() {
          return stopPool_ || epochGeneration_ != localGen;
        });
        if (stopPool_) return;
        localGen = epochGeneration_;
        totalWorkers = activeWorkerCount_;
        epochQuantum = currentEpochQuantum_;
      }
      if (workerId < totalWorkers) {
        executeWorkerSlice(workerId, totalWorkers, epochQuantum);
        std::lock_guard<std::mutex> lock(poolMutex_);
        if (--remainingWorkers_ == 0) {
          doneCv_.notify_one();
        }
      }
    }
  }

  static void checkAddress(std::uint32_t addressValue) {
    if (addressValue >= kMemoryWords) {
      throw std::out_of_range("MDP memory address exceeds 20 bits");
    }
  }

  inline void writeNodeMemory(Node& node, std::uint32_t addressValue,
                              Word value, std::uint64_t& invalidations) {
    const std::uint32_t masked = addressValue & kAddressMask;
    const Word maskedValue = value & kWordMask;
    const std::uint32_t pageIndex = masked >> 8;
    const std::uint32_t offset = masked & 0xffu;
    if (__builtin_expect(node.isPrivate[pageIndex] != 0, 1)) {
      MemoryPage* page = node.rawPages[pageIndex];
      page->words[offset] = maskedValue;
      page->invalidateDecoded(invalidations);
      return;
    }
    cowWriteSlow(node, pageIndex, offset, maskedValue);
  }

  void cowWriteSlow(Node& node, std::uint32_t pageIndex, std::uint32_t offset,
                    Word maskedValue) {
    auto& entry = node.pages[pageIndex];
    if (!entry) {
      if (maskedValue == nil()) return;
      entry = std::make_shared<MemoryPage>();
      entry->words[offset] = maskedValue;
      node.rawPages[pageIndex] = entry.get();
      node.isPrivate[pageIndex] = 1;
      return;
    }
    if (entry->words[offset] == maskedValue) return;
    entry = std::make_shared<MemoryPage>(*entry);
    entry->words[offset] = maskedValue;
    node.rawPages[pageIndex] = entry.get();
    node.isPrivate[pageIndex] = 1;
  }

  void writeCommonWord(std::uint32_t addressValue, Word value) {
    checkAddress(addressValue);
    const std::uint32_t masked = addressValue & kAddressMask;
    const Word maskedValue = value & kWordMask;
    const std::uint32_t pageIndex = masked >> 8;
    const std::uint32_t offset = masked & 0xffu;
    auto& common = commonPages_[pageIndex];
    if (!common) {
      common = std::make_shared<MemoryPage>();
      common->words[offset] = maskedValue;
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        Node& node = nodes[i];
        if (!node.pages[pageIndex]) {
          node.pages[pageIndex] = common;
          node.rawPages[pageIndex] = common.get();
          node.isPrivate[pageIndex] = 0;
        } else {
          writeNodeMemory(node, masked, maskedValue,
                          stats_.decodedPageInvalidations);
        }
      }
    } else {
      common->words[offset] = maskedValue;
      common->invalidateDecoded(stats_.decodedPageInvalidations);
      if (static_cast<std::size_t>(common.use_count()) != nodes.size() + 1) {
        for (Node& node : nodes) {
          if (node.pages[pageIndex] != common) {
            writeNodeMemory(node, masked, maskedValue,
                            stats_.decodedPageInvalidations);
          }
        }
      }
    }
    if (activeWorklist_.size() < nodes.size()) {
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        wakeNode(i);
      }
    }
  }

  inline void wakeNode(std::size_t nodeIndex) {
    Node& node = nodes[nodeIndex];
    if (node.catastrophe) return;
    node.sleeping = false;
    if (!node.inWorklist) {
      node.inWorklist = true;
      const auto idx32 = static_cast<std::uint32_t>(nodeIndex);
      if (!activeWorklist_.empty() && idx32 < activeWorklist_.back()) {
        worklistUnsorted_ = true;
      }
      activeWorklist_.push_back(idx32);
    }
  }

  void commitNodeNnr(std::size_t nodeIndex) {
    Node& node = nodes[nodeIndex];
    const std::uint16_t oldKey = node.committedNnr;
    const std::uint16_t newKey = static_cast<std::uint16_t>(node.nnr);
    if (oldKey == newKey) return;
    node.committedNnr = newKey;
    if (nnrCount_[oldKey] > 0) {
      --nnrCount_[oldKey];
      if (nnrCount_[oldKey] == 0) {
        nnrOwner_[oldKey] = kNoNode;
      } else if (nnrOwner_[oldKey] == nodeIndex) {
        nnrOwner_[oldKey] = kNoNode;
        for (std::size_t idx = nodeIndex + 1; idx < nodes.size(); ++idx) {
          if (nodes[idx].committedNnr == oldKey) {
            nnrOwner_[oldKey] = idx;
            break;
          }
        }
      }
    }
    ++nnrCount_[newKey];
    if (nnrOwner_[newKey] == kNoNode || nodeIndex < nnrOwner_[newKey]) {
      nnrOwner_[newKey] = nodeIndex;
    }
  }

  void resetNode(Node& node) {
    for (std::size_t ctx = 0; ctx < kContexts; ++ctx) {
      node.context[ctx] = {};
      for (auto& value : node.context[ctx].r) value = nil();
      for (auto& value : node.context[ctx].a) {
        value = address(false, false, 0, 0);
      }
      node.context[ctx].ip = instructionPointer(
          true, false, ctx == kBackground ? 0x1000u : 0u, false,
          ctx == kBackground);
      node.context[ctx].fip = instructionPointer(true, false, 0, false, true);
    }
    for (std::size_t prio = 0; prio < kPriorities; ++prio) {
      node.id[prio].fill(nil());
      node.fir[prio] = nil();
      node.fop0[prio] = nil();
      node.fop1[prio] = nil();
      node.qbm[prio] = address(false, true, 0, 0);
      node.qhl[prio] = address(false, false, 0, 0);
      node.queueAddressing[prio] = false;
      node.activeMessage[prio] = false;
    }
    node.tbm = address(false, false, 0, 0);
    node.nnr = 0;
    node.committedNnr = 0;
    node.mar = 0;
    node.priority = false;
    node.background = true;
    node.interruptMask = true;
    node.externalInterrupt = false;
    node.dramErrorEnabled = false;
    node.dramErrorAddress = 0;
    node.lastFault = Fault::Catastrophe;
    node.catastrophe = false;
    node.sleeping = false;
    node.inWorklist = true;
    node.replacementWay = false;
    node.retired = 0;
    node.send = {};
  }

  void reset() {
    activeWorklist_.clear();
    activeWorklist_.reserve(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
      resetNode(nodes[i]);
      activeWorklist_.push_back(static_cast<std::uint32_t>(i));
    }
    worklistUnsorted_ = false;
    nnrOwner_.fill(kNoNode);
    nnrCount_.fill(0);
    nnrOwner_[0] = 0;
    nnrCount_[0] = static_cast<std::uint32_t>(nodes.size());
    stats_ = {};
  }

  static inline std::size_t currentContext(const Node& node) {
    return node.background ? kBackground : std::size_t{node.priority};
  }

  static inline bool queuePending(const Node& node, bool priority) {
    return length(node.qhl[priority]) >= 4u;
  }

  static inline bool queueFull(const Node& node, bool priority) {
    return std::uint32_t{length(node.qhl[priority])}
        >= queueCapacity(node.qbm[priority]);
  }

  static inline bool dramError(const Node& node, std::uint32_t addressValue) {
    return __builtin_expect(node.dramErrorEnabled, 0)
        && addressValue == node.dramErrorAddress && addressValue >= 0x2000u;
  }

  static inline bool hasPendingAsyncOrDispatch(const Node& node) {
    if (node.interruptMask) return false;
    const std::size_t ctx = currentContext(node);
    const Word currentIp = node.context[ctx].ip;
    if (!faultMode(currentIp)) {
      if (node.externalInterrupt) return true;
      if (!node.background && queueFull(node, node.priority)) return true;
    }
    if (queuePending(node, true) && !node.activeMessage[1]
        && (node.background || !node.priority)) {
      return true;
    }
    if (queuePending(node, false) && !node.activeMessage[0]
        && node.background) {
      return true;
    }
    return false;
  }

  void raiseFault(Node& node, const FaultContext& fc, Fault requested,
                  Word operand0, Word operand1, bool instructionSpecific) {
    Fault selected = requested;
    if (faultMode(node.context[fc.context].ip)) {
      selected = Fault::Catastrophe;
    }
    node.lastFault = selected;
    node.context[fc.context].fip = node.context[fc.context].ip;
    node.fir[fc.priority] = instructionSpecific
        ? instructionPair(0, fc.instruction) : nil();
    node.fop0[fc.priority] = operand0;
    node.fop1[fc.priority] = operand1;

    const std::uint32_t vectorAddress = 0x40u
        + (std::uint32_t{fc.priority} << 5)
        + static_cast<std::uint8_t>(selected);
    const Word vector = node.readMem(vectorAddress);
    if (dramError(node, vectorAddress) || tag(vector) != Tag::Ip) {
      if (selected == Fault::Catastrophe) {
        node.catastrophe = true;
        return;
      }
      raiseFault(node, fc, Fault::Catastrophe, operand0, operand1,
                 instructionSpecific);
      return;
    }
    node.context[fc.context].ip = vector;
    node.background = (fc.context == kBackground);
    node.priority = fc.priority;
  }

  void asynchronousFault(Node& node, Fault fault) {
    FaultContext fc;
    fc.context = currentContext(node);
    fc.priority = node.priority;
    fc.background = node.background;
    raiseFault(node, fc, fault, nil(), nil(), false);
  }

  static inline std::size_t registerModeContext(bool execBackground,
                                                bool execPriority,
                                                bool backgroundSelect,
                                                bool prioritySelect) {
    const bool useBackground = backgroundSelect ^ execBackground;
    if (useBackground) return kBackground;
    return static_cast<std::size_t>(execPriority ^ prioritySelect);
  }

  static Word readSpecial(const Node& node, bool execBackground,
                          bool execPriority, std::uint8_t encoded,
                          bool& valid) {
    const std::size_t selectedContext = registerModeContext(
        execBackground, execPriority, bit(encoded, 6), bit(encoded, 5));
    const std::uint8_t number = encoded & 0x1fu;
    const bool selectedPriority = execPriority ^ bit(encoded, 5);
    valid = true;
    if (number <= 0x03) return node.context[selectedContext].r[number];
    if (number <= 0x07) return node.context[selectedContext].a[number & 3u];
    if (number <= 0x0b) {
      return selectedContext == kBackground ? nil()
          : node.id[selectedContext & 1u][number & 3u];
    }
    switch (number) {
      case 0x0c: return node.context[selectedContext].fip;
      case 0x0d: return selectedContext == kBackground
          ? nil() : node.fir[selectedContext & 1u];
      case 0x0e: return selectedContext == kBackground
          ? nil() : node.fop0[selectedContext & 1u];
      case 0x0f: return selectedContext == kBackground
          ? nil() : node.fop1[selectedContext & 1u];
      case 0x10: return node.qbm[selectedPriority];
      case 0x11: return node.qhl[selectedPriority];
      case 0x12: return node.context[selectedContext].ip;
      case 0x13: return node.tbm;
      case 0x14: return integer(node.nnr);
      case 0x15: return integer(node.mar);
      case 0x18: return boolean(node.priority);
      case 0x19: return boolean(node.background);
      case 0x1a: return boolean(node.interruptMask);
      case 0x1b: return boolean(faultMode(node.context[selectedContext].ip));
      case 0x1c: return boolean(unchecked(node.context[selectedContext].ip));
      case 0x1d: return boolean(node.queueAddressing[selectedPriority]);
      default:
        valid = false;
        return nil();
    }
  }

  static bool writeSpecial(std::uint32_t nodeIndex, Node& node,
                           bool execBackground, bool execPriority,
                           std::uint8_t encoded, Word value,
                           WorkerScratch& scratch) {
    const std::size_t selectedContext = registerModeContext(
        execBackground, execPriority, bit(encoded, 6), bit(encoded, 5));
    const std::uint8_t number = encoded & 0x1fu;
    const bool selectedPriority = execPriority ^ bit(encoded, 5);
    if (number <= 0x03) {
      node.context[selectedContext].r[number] = value;
      return true;
    }
    if (number <= 0x07) {
      node.context[selectedContext].a[number & 3u] = value;
      return true;
    }
    if (number <= 0x0b) {
      if (selectedContext != kBackground) {
        node.id[selectedContext & 1u][number & 3u] = value;
      }
      return true;
    }
    switch (number) {
      case 0x0c: node.context[selectedContext].fip = value; return true;
      case 0x0d:
        if (selectedContext != kBackground) node.fir[selectedContext & 1u] = value;
        return true;
      case 0x0e:
        if (selectedContext != kBackground) node.fop0[selectedContext & 1u] = value;
        return true;
      case 0x0f:
        if (selectedContext != kBackground) node.fop1[selectedContext & 1u] = value;
        return true;
      case 0x10: node.qbm[selectedPriority] = value; return true;
      case 0x11: node.qhl[selectedPriority] = value; return true;
      case 0x12: node.context[selectedContext].ip = value; return true;
      case 0x13: node.tbm = value; return true;
      case 0x14: {
        const std::uint32_t newNnr = data(value);
        if (static_cast<std::uint16_t>(newNnr) != static_cast<std::uint16_t>(node.nnr)) {
          scratch.nnrChangedNodes.push_back(nodeIndex);
        }
        node.nnr = newNnr;
        return true;
      }
      case 0x15: return false;
      case 0x18: node.priority = bit(data(value), 0); return true;
      case 0x19: node.background = bit(data(value), 0); return true;
      case 0x1a: node.interruptMask = bit(data(value), 0); return true;
      case 0x1b: {
        std::uint32_t d = data(node.context[selectedContext].ip);
        d = (d & ~(1u << 30)) | (std::uint32_t{bit(data(value), 0)} << 30);
        node.context[selectedContext].ip
            = word(tag(node.context[selectedContext].ip), d);
        return true;
      }
      case 0x1c: {
        std::uint32_t d = data(node.context[selectedContext].ip);
        d = (d & ~(1u << 31)) | (std::uint32_t{bit(data(value), 0)} << 31);
        node.context[selectedContext].ip
            = word(tag(node.context[selectedContext].ip), d);
        return true;
      }
      case 0x1d:
        node.queueAddressing[selectedPriority] = bit(data(value), 0);
        return true;
      default: return false;
    }
  }

  static inline std::uint32_t tableRow(const Node& node, Word key) {
    return (base(node.tbm)
            | ((data(key) & kAddressMask) & std::uint32_t{length(node.tbm)}))
        & 0xffffcu;
  }

  void dispatch(Node& node, bool priority) {
    const std::uint32_t head = base(node.qhl[priority]);
    const Word header = node.readMem(head);
    if (dramError(node, head)) {
      FaultContext fc{std::size_t{priority}, priority, false, 0};
      raiseFault(node, fc, Fault::DramError, nil(), nil(), false);
      return;
    }
    if (tag(header) != Tag::Msg || length(header) == 0) {
      FaultContext fc{std::size_t{priority}, priority, false, 0};
      raiseFault(node, fc, Fault::Message, nil(), nil(), false);
      return;
    }
    node.priority = priority;
    node.background = false;
    node.activeMessage[priority] = true;
    node.queueAddressing[priority] = true;
    node.context[priority].a[3] = address(false, false, head, length(header));
    node.context[priority].ip = instructionPointer(
        bit(data(header), 31), bit(data(header), 30), base(header), false, true);
  }

  bool deliverPendingSend(const PendingSend& pending) {
    if (pending.words.empty()) return false;
    const std::size_t destIndex = nnrOwner_[pending.destination];
    if (destIndex == kNoNode) return false;
    Node& dest = nodes[destIndex];
    const bool prio = pending.priority;
    if (bit(data(dest.qbm[prio]), 30)) return false;
    const std::uint32_t allocated = align4(
        static_cast<std::uint32_t>(pending.words.size()));
    const std::uint32_t capacity = queueCapacity(dest.qbm[prio]);
    const std::uint32_t occupancy = length(dest.qhl[prio]);
    if (occupancy + allocated > capacity) return false;
    const std::uint32_t queueBase = base(dest.qbm[prio]);
    const std::uint32_t mask = length(dest.qbm[prio]);
    const std::uint32_t tail = queueBase
        | ((base(dest.qhl[prio]) + occupancy) & mask);
    for (std::uint32_t index = 0; index < allocated; ++index) {
      const std::uint32_t location = queueBase | ((tail + index) & mask);
      writeNodeMemory(dest, location,
                      index < pending.words.size() ? pending.words[index] : nil(),
                      stats_.decodedPageInvalidations);
    }
    dest.qhl[prio] = updateAddressFields(
        dest.qhl[prio], base(dest.qhl[prio]),
        static_cast<std::uint16_t>(occupancy + allocated));
    wakeNode(destIndex);
    return true;
  }

  // Hot execution quantum loop for one node using pre-decoded pages and
  // computed-goto dispatch.
  void executeNodeQuantum(std::uint32_t nodeIndex, std::size_t budget,
                          WorkerScratch& scratch) {
    Node& node = nodes[nodeIndex];
    if (__builtin_expect(node.catastrophe || node.sleeping, 0)) return;

    std::uint32_t cachedPageIdx = ~0u;
    MemoryPage* cachedRawPage = nullptr;
    DecodedPage* cachedDecodedPage = nullptr;

    std::uint64_t eventsDone = 0;

    auto invalidateLocalCache = [&](std::uint32_t writtenAddr) {
      if (__builtin_expect((writtenAddr >> 8) == cachedPageIdx, 0)) {
        cachedPageIdx = ~0u;
        cachedRawPage = nullptr;
        cachedDecodedPage = nullptr;
      }
    };

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    static const void* const kDispatch[64] = {
        &&OP_NOP,          // 0x00
        &&OP_READ,         // 0x01
        &&OP_WRITE,        // 0x02
        &&OP_READR,        // 0x03
        &&OP_WRITER,       // 0x04
        &&OP_READTAG,      // 0x05
        &&OP_WRITETAG,     // 0x06
        &&OP_LOADIP,       // 0x07
        &&OP_LOADIPR,      // 0x08
        &&OP_CHECK,        // 0x09
        &&OP_CARRY,        // 0x0a
        &&OP_ADD,          // 0x0b
        &&OP_SUB,          // 0x0c
        &&OP_ILLEGAL,      // 0x0d
        &&OP_MULH,         // 0x0e
        &&OP_MUL,          // 0x0f
        &&OP_ASH,          // 0x10
        &&OP_LSH,          // 0x11
        &&OP_ROT,          // 0x12
        &&OP_ILLEGAL,      // 0x13
        &&OP_ILLEGAL,      // 0x14
        &&OP_ILLEGAL,      // 0x15
        &&OP_ILLEGAL,      // 0x16
        &&OP_ILLEGAL,      // 0x17
        &&OP_AND,          // 0x18
        &&OP_OR,           // 0x19
        &&OP_XOR,          // 0x1a
        &&OP_FFB,          // 0x1b
        &&OP_NOT,          // 0x1c
        &&OP_NEG,          // 0x1d
        &&OP_ILLEGAL,      // 0x1e
        &&OP_ILLEGAL,      // 0x1f
        &&OP_LESS,         // 0x20
        &&OP_LE,           // 0x21
        &&OP_GE,           // 0x22
        &&OP_GREATER,      // 0x23
        &&OP_EQDATA,       // 0x24
        &&OP_NEQDATA,      // 0x25
        &&OP_EQUAL,        // 0x26
        &&OP_NEQUAL,       // 0x27
        &&OP_TRANSLATE,    // 0x28
        &&OP_ENTER,        // 0x29
        &&OP_INVALIDATE,   // 0x2a
        &&OP_ILLEGAL,      // 0x2b
        &&OP_ILLEGAL,      // 0x2c
        &&OP_PROBE,        // 0x2d
        &&OP_ILLEGAL,      // 0x2e
        &&OP_ILLEGAL,      // 0x2f
        &&OP_SUSPEND,      // 0x30
        &&OP_CALL,         // 0x31
        &&OP_ILLEGAL,      // 0x32
        &&OP_ILLEGAL,      // 0x33
        &&OP_SEND,         // 0x34
        &&OP_SENDEND,      // 0x35
        &&OP_SEND2,        // 0x36
        &&OP_SEND2END,     // 0x37
        &&OP_BRANCH,       // 0x38
        &&OP_ILLEGAL,      // 0x39
        &&OP_BNIL,         // 0x3a
        &&OP_BNNIL,        // 0x3b
        &&OP_BFALSE,       // 0x3c
        &&OP_BTRUE,        // 0x3d
        &&OP_BZERO,        // 0x3e
        &&OP_BNZERO,       // 0x3f
    };
#define FAST_DISPATCH(op) goto *kDispatch[(op)]
#define FAST_LABEL(OpEnum, Label) Label:
#define FAST_DEFAULT(Label) Label:
#else
#define FAST_DISPATCH(op) switch (static_cast<Opcode>(op))
#define FAST_LABEL(OpEnum, Label) case Opcode::OpEnum:
#define FAST_DEFAULT(Label) default:
#endif

    while (eventsDone < budget) {
      if (__builtin_expect(node.catastrophe, 0)) break;

      const std::size_t ctxIdx = currentContext(node);
      Context& ctx = node.context[ctxIdx];
      const Word fetchIp = ctx.ip;

      // Fast combined async interrupt / queue-full / message dispatch check.
      if (__builtin_expect(!node.interruptMask, 1)) {
        const bool fm = faultMode(fetchIp);
        const bool canInt = !fm && node.externalInterrupt;
        const bool canQFull = !fm && !node.background
                           && queueFull(node, node.priority);
        const bool canDisp1 = !node.activeMessage[1]
                           && (node.background || !node.priority)
                           && length(node.qhl[1]) >= 4u;
        const bool canDisp0 = node.background && !node.activeMessage[0]
                           && length(node.qhl[0]) >= 4u;
        if (__builtin_expect(canInt || canQFull || canDisp1 || canDisp0, 0)) {
          if (canInt) {
            asynchronousFault(node, Fault::Interrupt);
          } else if (canQFull) {
            asynchronousFault(node, Fault::Queue);
          } else if (canDisp1) {
            dispatch(node, true);
          } else {
            dispatch(node, false);
          }
          ++eventsDone;
          continue;
        }
      }

      // Compute fetch address.
      const std::uint32_t fetchWordOffset = base(fetchIp);
      std::uint32_t location = 0;
      if (__builtin_expect(absoluteA0(fetchIp), 1)) {
        location = priorityMap(fetchWordOffset, node.priority);
      } else {
        const Word a0 = ctx.a[0];
        if (__builtin_expect(bit(data(a0), 30), 0)) {
          FaultContext fc{ctxIdx, node.priority, node.background, 0};
          raiseFault(node, fc, Fault::InvalidAddress, nil(), nil(), false);
          ++eventsDone;
          continue;
        }
        const std::uint16_t a0Len = length(a0);
        if (__builtin_expect(a0Len != 0 && fetchWordOffset >= a0Len, 0)) {
          FaultContext fc{ctxIdx, node.priority, node.background, 0};
          raiseFault(node, fc, Fault::Limit, nil(), nil(), false);
          ++eventsDone;
          continue;
        }
        location = priorityMap(base(a0) + fetchWordOffset, node.priority);
      }

      if (__builtin_expect(dramError(node, location), 0)) {
        FaultContext fc{ctxIdx, node.priority, node.background, 0};
        raiseFault(node, fc, Fault::DramError, nil(), nil(), false);
        ++eventsDone;
        continue;
      }

      // Fetch from cached pre-decoded page.
      const std::uint32_t pageIdx = location >> 8;
      const std::uint32_t pageOff = location & 0xffu;
      if (__builtin_expect(pageIdx != cachedPageIdx, 0)) {
        MemoryPage* rp = node.rawPages[pageIdx];
        if (__builtin_expect(rp == nullptr, 0)) {
          // Null page -> all nil() constants.
          ctx.r[0] = nil();
          std::uint32_t nextData = data(fetchIp);
          nextData &= ~((kAddressMask << 10) | (1u << 9));
          nextData |= ((fetchWordOffset + 1u) & kAddressMask) << 10;
          ctx.ip = word(tag(fetchIp), nextData);
          ++eventsDone;
          continue;
        }
        cachedPageIdx = pageIdx;
        cachedRawPage = rp;
        cachedDecodedPage = rp->getOrBuildDecoded(scratch.decodedPageBuilds);
      }

      const DecodedWord& dw = cachedDecodedPage->words[pageOff];
      if (!dw.isInstruction) {
        ctx.r[0] = cachedRawPage->words[pageOff];
        std::uint32_t nextData = data(fetchIp);
        nextData &= ~((kAddressMask << 10) | (1u << 9));
        nextData |= ((fetchWordOffset + 1u) & kAddressMask) << 10;
        ctx.ip = word(tag(fetchIp), nextData);
        ++eventsDone;
        continue;
      }

      const DecodedSlot& slot = dw.slots[phase(fetchIp) ? 1 : 0];
      const bool execPrio = node.priority;
      const bool execBg = node.background;
      const bool checked = !unchecked(fetchIp);
      const Word rs = ctx.r[slot.op1];
      ctx.ip = incrementIp(fetchIp);

      // Decode op0 operand using pre-classified op0Kind.
      Word op0Val = nil();
      std::uint32_t memAddr = 0;
      bool isMemory = false;

      switch (slot.op0Kind) {
        case kOp0DataReg:
          op0Val = ctx.r[slot.op0Reg];
          break;
        case kOp0Const:
        case kOp0Imm:
          op0Val = slot.constVal;
          break;
        case kOp0AddrReg:
          op0Val = ctx.a[slot.op0Reg];
          break;
        case kOp0RegisterMode:
          break;
        case kOp0MemReg:
        case kOp0MemImm: {
          isMemory = true;
          std::uint32_t offset = 0;
          if (slot.op0Kind == kOp0MemReg) {
            const Word offsetWord = ctx.r[slot.op0Reg];
            offset = data(offsetWord) & kAddressMask;
            if (__builtin_expect(checked && tag(offsetWord) != Tag::Int, 0)) {
              FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
              raiseFault(node, fc, typeFaultFor(offsetWord), nil(), rs, true);
              ++eventsDone;
              continue;
            }
          } else {
            offset = slot.memImmOffset;
          }
          const std::uint8_t addrReg = slot.op0AddrReg;
          const Word selectedAddress = ctx.a[addrReg];
          if (addrReg == 0 && absoluteA0(ctx.ip)) {
            memAddr = priorityMap(offset, execPrio);
          } else if (__builtin_expect(bit(data(selectedAddress), 30), 0)) {
            FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
            raiseFault(node, fc, Fault::InvalidAddress, nil(), rs, true);
            ++eventsDone;
            continue;
          } else if (__builtin_expect(
                         length(selectedAddress) != 0
                             && offset >= length(selectedAddress),
                         0)) {
            FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
            raiseFault(node, fc, Fault::Limit, nil(), rs, true);
            ++eventsDone;
            continue;
          } else if (!execBg && node.queueAddressing[execPrio]
                     && addrReg == 3) {
            if (__builtin_expect(
                    slot.opcode != static_cast<std::uint8_t>(Opcode::Write)
                        && offset >= length(node.qhl[execPrio]),
                    0)) {
              FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
              raiseFault(node, fc, Fault::Early, nil(), rs, true);
              ++eventsDone;
              continue;
            }
            memAddr = base(node.qbm[execPrio])
                | ((base(selectedAddress) + offset)
                   & std::uint32_t{length(node.qbm[execPrio])});
          } else {
            memAddr = priorityMap(base(selectedAddress) + offset, execPrio);
          }
          memAddr &= kAddressMask;
          const Opcode op = static_cast<Opcode>(slot.opcode);
          if (__builtin_expect(op != Opcode::Translate && op != Opcode::Probe, 1)) {
            node.mar = memAddr;
            if (op != Opcode::Write) {
              op0Val = node.readMem(memAddr);
              if (__builtin_expect(dramError(node, memAddr), 0)) {
                FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
                raiseFault(node, fc, Fault::DramError, op0Val, rs, true);
                ++eventsDone;
                continue;
              }
            }
          }
          break;
        }
      }

      auto faultNow = [&](Fault f) {
        FaultContext fc{ctxIdx, execPrio, execBg, slot.raw};
        raiseFault(node, fc, f, op0Val, rs, true);
        ++eventsDone;
      };

      FAST_DISPATCH(slot.opcode);

#if !defined(__GNUC__) && !defined(__clang__)
      {
#endif

      FAST_LABEL(Nop, OP_NOP)
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(Read, OP_READ)
        if (__builtin_expect(checked && tag(op0Val) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = op0Val;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(Write, OP_WRITE)
        if (__builtin_expect(!isMemory, 0)) {
          faultNow(Fault::IllegalInstruction);
          goto NEXT_INSN;
        }
        if (__builtin_expect(!isRomAddress(memAddr), 1)) {
          writeNodeMemory(node, memAddr, rs, scratch.decodedPageInvalidations);
          invalidateLocalCache(memAddr);
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(ReadR, OP_READR) {
        bool valid = false;
        const Word value = readSpecial(node, execBg, execPrio, slot.op0, valid);
        if (__builtin_expect(!valid, 0)) {
          faultNow(Fault::IllegalInstruction);
          goto NEXT_INSN;
        }
        if (__builtin_expect(checked && tag(value) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = value;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(LoadIpR, OP_LOADIPR) {
        bool valid = false;
        const Word value = readSpecial(node, execBg, execPrio, slot.op0, valid);
        if (__builtin_expect(!valid, 0)) {
          faultNow(Fault::IllegalInstruction);
          goto NEXT_INSN;
        }
        if (__builtin_expect(checked && tag(value) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        if (__builtin_expect(checked && tag(value) != Tag::Ip, 0)) {
          faultNow(typeFaultFor(value));
          goto NEXT_INSN;
        }
        ctx.ip = value;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(WriteR, OP_WRITER) {
        const std::uint8_t number = slot.op0 & 0x1fu;
        if (checked) {
          if (number >= 0x04u && number <= 0x07u && tag(rs) != Tag::Addr) {
            faultNow(typeFaultFor(rs));
            goto NEXT_INSN;
          }
          if (number == 0x12u && tag(rs) != Tag::Ip) {
            faultNow(typeFaultFor(rs));
            goto NEXT_INSN;
          }
        }
        if (__builtin_expect(
                !writeSpecial(nodeIndex, node, execBg, execPrio, slot.op0, rs,
                              scratch),
                0)) {
          faultNow(Fault::IllegalInstruction);
          goto NEXT_INSN;
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(ReadTag, OP_READTAG)
        if (__builtin_expect(checked && tag(op0Val) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = integer(static_cast<std::uint8_t>(tag(op0Val)));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(WriteTag, OP_WRITETAG) {
        const std::uint32_t right = data(op0Val);
        if (__builtin_expect(checked && tag(op0Val) != Tag::Int, 0)) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (__builtin_expect(right > 15u, 0)) {
          faultNow(Fault::Type);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(static_cast<Tag>(right & 0xfu), data(rs));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(LoadIp, OP_LOADIP)
        if (__builtin_expect(checked && tag(op0Val) != Tag::Ip, 0)) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.ip = op0Val;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(Check, OP_CHECK) {
        const std::uint32_t right = data(op0Val);
        if (__builtin_expect(checked && tag(op0Val) != Tag::Int, 0)) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = boolean(
            static_cast<std::uint8_t>(tag(rs)) == (right & 0xfu));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Add, OP_ADD) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        // Checked INT fast path.
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          std::int32_t sum = 0;
          const bool ovf = __builtin_add_overflow(
              static_cast<std::int32_t>(left),
              static_cast<std::int32_t>(right), &sum);
          if (__builtin_expect(checked && ovf, 0)) {
            faultNow(Fault::Overflow);
            goto NEXT_INSN;
          }
          ctx.r[slot.op2] = kIntTagBits | static_cast<std::uint32_t>(sum);
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        if (checked) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(tag(rs), left + right);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Sub, OP_SUB) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          std::int32_t diff = 0;
          const bool ovf = __builtin_sub_overflow(
              static_cast<std::int32_t>(left),
              static_cast<std::int32_t>(right), &diff);
          if (__builtin_expect(checked && ovf, 0)) {
            faultNow(Fault::Overflow);
            goto NEXT_INSN;
          }
          ctx.r[slot.op2] = kIntTagBits | static_cast<std::uint32_t>(diff);
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        if (checked) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(tag(rs), left - right);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Carry, OP_CARRY) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (checked && (tag(rs) != Tag::Int || tag(op0Val) != Tag::Int)) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const std::uint32_t result = left + right;
        if (checked && addOverflow(left, right, result)) {
          faultNow(Fault::Overflow);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = integer(left > ~right ? 1u : 0u);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Mul, OP_MUL)
      FAST_LABEL(MulHigh, OP_MULH) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (checked && (tag(rs) != Tag::Int || tag(op0Val) != Tag::Int)) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const std::int64_t product = std::int64_t{static_cast<std::int32_t>(left)}
                                   * static_cast<std::int32_t>(right);
        const std::uint64_t bits = static_cast<std::uint64_t>(product);
        if (checked
            && static_cast<std::int64_t>(static_cast<std::int32_t>(bits))
                   != product) {
          faultNow(Fault::Overflow);
          goto NEXT_INSN;
        }
        const std::uint32_t result =
            (slot.opcode == static_cast<std::uint8_t>(Opcode::Mul))
                ? static_cast<std::uint32_t>(bits)
                : static_cast<std::uint32_t>(bits >> 32);
        ctx.r[slot.op2] = word(checked ? Tag::Int : tag(rs), result);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(ArithmeticShift, OP_ASH) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (checked && (tag(rs) != Tag::Int || tag(op0Val) != Tag::Int)) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const auto amount = static_cast<std::int32_t>(right);
        const std::uint32_t shifted = arithmeticShift(left, amount);
        if (checked && amount > 0) {
          const std::uint32_t restored = arithmeticShift(shifted, -amount);
          if (restored != left) {
            faultNow(Fault::Overflow);
            goto NEXT_INSN;
          }
        }
        ctx.r[slot.op2] = word(checked ? Tag::Int : tag(rs), shifted);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(LogicalShift, OP_LSH) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (checked && (tag(rs) != Tag::Int || tag(op0Val) != Tag::Int)) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const auto amount = static_cast<std::int32_t>(right);
        const std::uint32_t shifted = logicalShift(left, amount);
        if (checked && amount > 0) {
          const std::uint32_t restored = logicalShift(shifted, -amount);
          if (restored != left) {
            faultNow(Fault::Overflow);
            goto NEXT_INSN;
          }
        }
        ctx.r[slot.op2] = word(checked ? Tag::Int : tag(rs), shifted);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Rotate, OP_ROT) {
        const std::uint32_t left = data(rs);
        const std::uint32_t right = data(op0Val);
        if (checked && (tag(rs) != Tag::Int || tag(op0Val) != Tag::Int)) {
          faultNow(tag(rs) != Tag::Int ? typeFaultFor(rs) : typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(checked ? Tag::Int : tag(rs),
                               rotateLeft(left, right));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(And, OP_AND) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          ctx.r[slot.op2] = kIntTagBits | (data(rs) & data(op0Val));
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        const bool legal = (tag(rs) == Tag::Int && tag(op0Val) == Tag::Int)
                        || (tag(rs) == Tag::Bool && tag(op0Val) == Tag::Bool);
        if (checked && !legal) {
          faultNow(tag(rs) != Tag::Int && tag(rs) != Tag::Bool
                       ? typeFaultFor(rs)
                       : (tag(op0Val) != Tag::Int && tag(op0Val) != Tag::Bool)
                           ? typeFaultFor(op0Val) : Fault::Type);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(tag(rs), data(rs) & data(op0Val));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Or, OP_OR) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          ctx.r[slot.op2] = kIntTagBits | (data(rs) | data(op0Val));
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        const bool legal = (tag(rs) == Tag::Int && tag(op0Val) == Tag::Int)
                        || (tag(rs) == Tag::Bool && tag(op0Val) == Tag::Bool);
        if (checked && !legal) {
          faultNow(tag(rs) != Tag::Int && tag(rs) != Tag::Bool
                       ? typeFaultFor(rs)
                       : (tag(op0Val) != Tag::Int && tag(op0Val) != Tag::Bool)
                           ? typeFaultFor(op0Val) : Fault::Type);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(tag(rs), data(rs) | data(op0Val));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Xor, OP_XOR) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          ctx.r[slot.op2] = kIntTagBits | (data(rs) ^ data(op0Val));
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        const bool legal = (tag(rs) == Tag::Int && tag(op0Val) == Tag::Int)
                        || (tag(rs) == Tag::Bool && tag(op0Val) == Tag::Bool);
        if (checked && !legal) {
          faultNow(tag(rs) != Tag::Int && tag(rs) != Tag::Bool
                       ? typeFaultFor(rs)
                       : (tag(op0Val) != Tag::Int && tag(op0Val) != Tag::Bool)
                           ? typeFaultFor(op0Val) : Fault::Type);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(tag(rs), data(rs) ^ data(op0Val));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(FindFirstBit, OP_FFB)
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = integer(findFirstBit(data(op0Val)));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(Not, OP_NOT) {
        const std::uint32_t right = data(op0Val);
        if (checked && tag(op0Val) != Tag::Int && tag(op0Val) != Tag::Bool) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (tag(op0Val) == Tag::Bool) {
          ctx.r[slot.op2] = word(Tag::Bool, right ^ 1u);
        } else {
          ctx.r[slot.op2] = word(checked ? Tag::Int : tag(op0Val), ~right);
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Negate, OP_NEG) {
        const std::uint32_t right = data(op0Val);
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (checked && right == 0x8000'0000u) {
          faultNow(Fault::Overflow);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = word(checked ? Tag::Int : tag(op0Val), 0u - right);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Less, OP_LESS)
      FAST_LABEL(LessEqual, OP_LE)
      FAST_LABEL(GreaterEqual, OP_GE)
      FAST_LABEL(Greater, OP_GREATER) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          const auto sl = static_cast<std::int32_t>(data(rs));
          const auto sr = static_cast<std::int32_t>(data(op0Val));
          bool res = false;
          switch (static_cast<Opcode>(slot.opcode)) {
            case Opcode::Less: res = sl < sr; break;
            case Opcode::LessEqual: res = sl <= sr; break;
            case Opcode::GreaterEqual: res = sl >= sr; break;
            default: res = sl > sr; break;
          }
          ctx.r[slot.op2] = boolean(res);
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        const bool legal = tag(rs) == tag(op0Val)
            && (tag(rs) == Tag::Int || tag(rs) == Tag::Bool);
        if (checked && !legal) {
          faultNow(typeFaultFor(
              tag(rs) != Tag::Int && tag(rs) != Tag::Bool ? rs : op0Val));
          goto NEXT_INSN;
        }
        const auto sl = static_cast<std::int32_t>(data(rs));
        const auto sr = static_cast<std::int32_t>(data(op0Val));
        bool res = false;
        switch (static_cast<Opcode>(slot.opcode)) {
          case Opcode::Less: res = sl < sr; break;
          case Opcode::LessEqual: res = sl <= sr; break;
          case Opcode::GreaterEqual: res = sl >= sr; break;
          default: res = sl > sr; break;
        }
        ctx.r[slot.op2] = boolean(res);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(EqualData, OP_EQDATA)
      FAST_LABEL(NotEqualData, OP_NEQDATA) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          const bool eq = data(rs) == data(op0Val);
          ctx.r[slot.op2] = boolean(
              slot.opcode == static_cast<std::uint8_t>(Opcode::EqualData) ? eq
                                                                          : !eq);
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        const bool rsLegal = tag(rs) == Tag::Int || tag(rs) == Tag::Bool
                          || tag(rs) == Tag::Sym;
        const bool legal = rsLegal && tag(rs) == tag(op0Val);
        if (checked && !legal) {
          faultNow(typeFaultFor(!rsLegal ? rs : op0Val));
          goto NEXT_INSN;
        }
        const bool eq = data(rs) == data(op0Val);
        ctx.r[slot.op2] = boolean(
            slot.opcode == static_cast<std::uint8_t>(Opcode::EqualData) ? eq
                                                                        : !eq);
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Equal, OP_EQUAL)
      FAST_LABEL(NotEqual, OP_NEQUAL) {
        if (checked
            && (tag(rs) == Tag::CFuture || tag(rs) == Tag::Future
                || tag(op0Val) == Tag::CFuture || tag(op0Val) == Tag::Future)) {
          faultNow(tag(rs) == Tag::CFuture || tag(op0Val) == Tag::CFuture
                       ? Fault::CFuture
                       : Fault::Future);
          goto NEXT_INSN;
        }
        ctx.r[slot.op2] = boolean(
            slot.opcode == static_cast<std::uint8_t>(Opcode::Equal)
                ? (rs == op0Val)
                : (rs != op0Val));
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Translate, OP_TRANSLATE)
      FAST_LABEL(Probe, OP_PROBE) {
        if (slot.op0Kind != kOp0DataReg && slot.op0Kind != kOp0AddrReg) {
          faultNow(Fault::IllegalInstruction);
          goto NEXT_INSN;
        }
        if (checked && tag(rs) == Tag::CFuture) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        const std::uint32_t row = tableRow(node, rs);
        for (std::uint32_t idx = 0; idx < 4u; ++idx) {
          if (dramError(node, row + idx)) {
            faultNow(Fault::DramError);
            goto NEXT_INSN;
          }
        }
        const bool hit0 = node.readMem(row + 1u) == rs;
        const bool hit1 = node.readMem(row + 3u) == rs;
        const bool hit = hit0 || hit1;
        const Word result = hit1 ? node.readMem(row + 2u)
                                 : hit0 ? node.readMem(row) : nil();
        if (slot.opcode == static_cast<std::uint8_t>(Opcode::Translate)
            && (!hit || result == nil())) {
          faultNow(Fault::Translate);
          goto NEXT_INSN;
        }
        if (slot.op0Kind == kOp0DataReg) {
          ctx.r[slot.op0Reg] = result;
        } else {
          ctx.a[slot.op0Reg] = result;
          if (!execBg) {
            node.id[execPrio][slot.op0Reg] = rs;
          }
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Enter, OP_ENTER) {
        if (checked && tag(op0Val) == Tag::CFuture) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        const std::uint32_t row = tableRow(node, op0Val);
        for (std::uint32_t idx = 0; idx < 4u; ++idx) {
          if (dramError(node, row + idx)) {
            faultNow(Fault::DramError);
            goto NEXT_INSN;
          }
        }
        const bool hit0 = node.readMem(row + 1u) == op0Val;
        const bool hit1 = node.readMem(row + 3u) == op0Val;
        const bool way = hit1 || (!hit0 && node.replacementWay);
        const std::uint32_t dataAddr = (row + (way ? 2u : 0u)) & kAddressMask;
        const std::uint32_t keyAddr = (row + (way ? 3u : 1u)) & kAddressMask;
        if (!isRomAddress(dataAddr)) {
          writeNodeMemory(node, dataAddr, rs, scratch.decodedPageInvalidations);
          invalidateLocalCache(dataAddr);
        }
        if (!isRomAddress(keyAddr)) {
          writeNodeMemory(node, keyAddr, op0Val,
                          scratch.decodedPageInvalidations);
          invalidateLocalCache(keyAddr);
        }
        node.replacementWay = !node.replacementWay;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Invalidate, OP_INVALIDATE)
        for (std::size_t c = 0; c < kPriorities; ++c) {
          for (Word& addressValue : node.context[c].a) {
            std::uint32_t d = data(addressValue);
            d = (d & ~(1u << 30)) | (std::uint32_t{bit(d, 31)} << 30);
            addressValue = word(tag(addressValue), d);
          }
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;

      FAST_LABEL(Suspend, OP_SUSPEND) {
        if (execBg) {
          node.catastrophe = true;
          goto END_QUANTUM;
        }
        const std::uint32_t allocated = align4(length(ctx.a[3]));
        if (length(node.qhl[execPrio]) < allocated) {
          faultNow(Fault::Early);
          goto NEXT_INSN;
        }
        const std::uint32_t nextHead = base(node.qbm[execPrio])
            | ((base(node.qhl[execPrio]) + allocated)
               & std::uint32_t{length(node.qbm[execPrio])});
        node.qhl[execPrio] = updateAddressFields(
            node.qhl[execPrio], nextHead,
            static_cast<std::uint16_t>(length(node.qhl[execPrio]) - allocated));
        node.activeMessage[execPrio] = false;
        node.queueAddressing[execPrio] = false;
        if (execPrio && node.activeMessage[0]) {
          node.priority = false;
          node.background = false;
        } else {
          node.background = true;
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Call, OP_CALL) {
        const std::uint32_t right = data(op0Val);
        if (__builtin_expect(checked && tag(op0Val) != Tag::Int, 0)) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const std::uint32_t vectorAddress
            = (0x80u + (right & kAddressMask)) & kAddressMask;
        const Word vector = node.readMem(vectorAddress);
        if (__builtin_expect(dramError(node, vectorAddress), 0)) {
          faultNow(Fault::DramError);
          goto NEXT_INSN;
        }
        if (__builtin_expect(tag(vector) != Tag::Ip, 0)) {
          faultNow(typeFaultFor(vector));
          goto NEXT_INSN;
        }
        ctx.fip = ctx.ip;
        ctx.ip = vector;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(Send, OP_SEND)
      FAST_LABEL(Send2, OP_SEND2) {
        if (__builtin_expect(checked && tag(op0Val) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        const bool sendTwo =
            (slot.opcode == static_cast<std::uint8_t>(Opcode::Send2));
        const std::array<Word, 2> offered{op0Val, rs};
        const unsigned count = sendTwo ? 2u : 1u;
        for (unsigned index = 0; index < count; ++index) {
          if (!node.send.active) {
            node.send.active = true;
            node.send.destination =
                static_cast<std::uint16_t>(data(offered[index]));
            node.send.priority = (slot.op2 & 1u) != 0;
            node.send.words.clear();
          } else {
            node.send.words.push_back(offered[index]);
          }
        }
        node.interruptMask = true;
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(SendEnd, OP_SENDEND)
      FAST_LABEL(Send2End, OP_SEND2END) {
        if (__builtin_expect(checked && tag(op0Val) == Tag::CFuture, 0)) {
          faultNow(Fault::CFuture);
          goto NEXT_INSN;
        }
        const bool sendTwo =
            (slot.opcode == static_cast<std::uint8_t>(Opcode::Send2End));
        const std::array<Word, 2> offered{op0Val, rs};
        const unsigned count = sendTwo ? 2u : 1u;
        SendBuilder staged = node.send;
        bool localFail = false;
        for (unsigned index = 0; index < count; ++index) {
          if (!staged.active) {
            staged.active = true;
            staged.destination =
                static_cast<std::uint16_t>(data(offered[index]));
            staged.priority = (slot.op2 & 1u) != 0;
            staged.words.clear();
            if (count == 1u) {
              localFail = true;
              break;
            }
          } else {
            staged.words.push_back(offered[index]);
          }
        }
        if (localFail || staged.words.empty()) {
          faultNow(Fault::Send);
          goto NEXT_INSN;
        }
        // Buffer message for deterministic barrier delivery and end this
        // node's quantum cleanly so Fault::Send (if queue full / invalid)
        // triggers at the exact architectural point with unmodified node.send.
        PendingSend pending;
        pending.senderNode = nodeIndex;
        pending.destination = staged.destination;
        pending.priority = staged.priority;
        pending.execContext = static_cast<std::uint8_t>(ctxIdx);
        pending.execPriority = execPrio;
        pending.execBackground = execBg;
        pending.instructionIp = fetchIp;
        pending.instruction = slot.raw;
        pending.op0Val = op0Val;
        pending.rsVal = rs;
        pending.words = std::move(staged.words);
        scratch.outbox.push_back(std::move(pending));
        // End quantum; barrier will commit node.retired & eventsDone or raise Fault::Send.
        goto END_QUANTUM;
      }

      FAST_LABEL(Branch, OP_BRANCH) {
        if (__builtin_expect((slot.flags & kFlagSelfBranchHalt) != 0, 0)) {
          ctx.ip = branchIp(ctx.ip, fetchWordOffset, -1);
          ++node.retired;
          ++eventsDone;
          if (!hasPendingAsyncOrDispatch(node)) {
            node.sleeping = true;
            goto END_QUANTUM;
          }
          goto NEXT_INSN;
        }
        if (__builtin_expect(checked && tag(op0Val) != Tag::Int, 0)) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        const Word newIp = branchIp(
            ctx.ip, fetchWordOffset,
            signExtend(data(op0Val) & kAddressMask, 20));
        ctx.ip = newIp;
        ++node.retired;
        ++eventsDone;
        if (__builtin_expect(newIp == fetchIp && !isMemory, 0)) {
          if (!hasPendingAsyncOrDispatch(node)) {
            node.sleeping = true;
            goto END_QUANTUM;
          }
        }
        goto NEXT_INSN;
      }

      FAST_LABEL(BranchZero, OP_BZERO) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          if (data(rs) == 0u) {
            ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                              signExtend(data(op0Val) & kAddressMask, 20));
          }
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (checked && tag(rs) != Tag::Int) {
          faultNow(typeFaultFor(rs));
          goto NEXT_INSN;
        }
        if (data(rs) == 0u) {
          ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                            signExtend(data(op0Val) & kAddressMask, 20));
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(BranchNotZero, OP_BNZERO) {
        if (__builtin_expect(
                (((rs ^ kIntTagBits) | (op0Val ^ kIntTagBits)) >> 32) == 0,
                1)) {
          if (data(rs) != 0u) {
            ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                              signExtend(data(op0Val) & kAddressMask, 20));
          }
          ++node.retired;
          ++eventsDone;
          goto NEXT_INSN;
        }
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (checked && tag(rs) != Tag::Int) {
          faultNow(typeFaultFor(rs));
          goto NEXT_INSN;
        }
        if (data(rs) != 0u) {
          ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                            signExtend(data(op0Val) & kAddressMask, 20));
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(BranchFalse, OP_BFALSE)
      FAST_LABEL(BranchTrue, OP_BTRUE) {
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (checked && tag(rs) != Tag::Bool) {
          faultNow(typeFaultFor(rs));
          goto NEXT_INSN;
        }
        const bool isTrue = bit(data(rs), 0);
        const bool take =
            (slot.opcode == static_cast<std::uint8_t>(Opcode::BranchTrue))
                ? isTrue
                : !isTrue;
        if (take) {
          ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                            signExtend(data(op0Val) & kAddressMask, 20));
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_LABEL(BranchNil, OP_BNIL)
      FAST_LABEL(BranchNotNil, OP_BNNIL) {
        if (checked && tag(op0Val) != Tag::Int) {
          faultNow(typeFaultFor(op0Val));
          goto NEXT_INSN;
        }
        if (checked
            && (tag(rs) == Tag::CFuture || tag(rs) == Tag::Future)) {
          faultNow(typeFaultFor(rs));
          goto NEXT_INSN;
        }
        const bool isNil = (rs == nil());
        const bool take =
            (slot.opcode == static_cast<std::uint8_t>(Opcode::BranchNil))
                ? isNil
                : !isNil;
        if (take) {
          ctx.ip = branchIp(ctx.ip, fetchWordOffset,
                            signExtend(data(op0Val) & kAddressMask, 20));
        }
        ++node.retired;
        ++eventsDone;
        goto NEXT_INSN;
      }

      FAST_DEFAULT(OP_ILLEGAL)
        faultNow(Fault::IllegalInstruction);
        goto NEXT_INSN;

#if !defined(__GNUC__) && !defined(__clang__)
      }
#endif

    NEXT_INSN:;
    }

  END_QUANTUM:
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#undef FAST_DISPATCH
#undef FAST_LABEL
#undef FAST_DEFAULT

    scratch.eventsExecuted += eventsDone;
  }

  void executeWorkerSlice(std::size_t workerId, std::size_t totalWorkers,
                          std::size_t epochQuantum) {
    WorkerScratch& scratch = workerScratch_[workerId];
    scratch.outbox.clear();
    scratch.nnrChangedNodes.clear();
    scratch.eventsExecuted = 0;
    scratch.decodedPageBuilds = 0;
    scratch.decodedPageInvalidations = 0;

    const std::size_t totalActive = activeWorklist_.size();
    const std::size_t start = (totalActive * workerId) / totalWorkers;
    const std::size_t end = (totalActive * (workerId + 1)) / totalWorkers;
    for (std::size_t i = start; i < end; ++i) {
      executeNodeQuantum(activeWorklist_[i], epochQuantum, scratch);
    }
  }

  bool runEpoch(std::size_t epochQuantum) {
    if (activeWorklist_.empty()) return false;

    if (worklistUnsorted_) {
      std::sort(activeWorklist_.begin(), activeWorklist_.end());
      worklistUnsorted_ = false;
    }

    const std::size_t activeCount = activeWorklist_.size();
    const bool useParallelPool =
        threadCount_ > 1 && activeCount > 1
        && (activeCount >= 4 || activeCount * epochQuantum >= 256);
    const std::size_t workersUsed =
        useParallelPool ? std::min(threadCount_, activeCount) : 1u;

    if (workersUsed == 1u) {
      executeWorkerSlice(0, 1, epochQuantum);
    } else {
      {
        std::lock_guard<std::mutex> lock(poolMutex_);
        activeWorkerCount_ = workersUsed;
        currentEpochQuantum_ = epochQuantum;
        remainingWorkers_ = workersUsed - 1;
        ++epochGeneration_;
      }
      startCv_.notify_all();
      executeWorkerSlice(0, workersUsed, epochQuantum);
      {
        std::unique_lock<std::mutex> lock(poolMutex_);
        doneCv_.wait(lock, [&]() { return remainingWorkers_ == 0; });
      }
    }

    // Epoch barrier: aggregate stats, commit NNR updates, compact sleeping
    // nodes off the worklist, and deliver all buffered messages in
    // deterministic (senderNode, sendOrder) order.
    for (std::size_t w = 0; w < workersUsed; ++w) {
      WorkerScratch& scratch = workerScratch_[w];
      stats_.totalEvents += scratch.eventsExecuted;
      stats_.decodedPageBuilds += scratch.decodedPageBuilds;
      stats_.decodedPageInvalidations += scratch.decodedPageInvalidations;
      for (std::uint32_t changedNode : scratch.nnrChangedNodes) {
        commitNodeNnr(changedNode);
      }
    }

    // Compact active worklist, parking sleeping or catastrophically halted nodes.
    std::size_t writePos = 0;
    for (std::size_t readPos = 0; readPos < activeWorklist_.size(); ++readPos) {
      const std::uint32_t idx = activeWorklist_[readPos];
      Node& node = nodes[idx];
      if (node.catastrophe || node.sleeping) {
        node.inWorklist = false;
      } else {
        activeWorklist_[writePos++] = idx;
      }
    }
    activeWorklist_.resize(writePos);

    // Deliver buffered messages in deterministic (senderNode, sendOrder) order.
    for (std::size_t w = 0; w < workersUsed; ++w) {
      WorkerScratch& scratch = workerScratch_[w];
      for (const PendingSend& pending : scratch.outbox) {
        Node& sender = nodes[pending.senderNode];
        if (deliverPendingSend(pending)) {
          sender.send.active = false;
          sender.send.destination = 0;
          sender.send.priority = false;
          sender.send.words.clear();
          sender.interruptMask = false;
          ++sender.retired;
          ++stats_.totalEvents;
          ++stats_.messagesDelivered;
        } else {
          FaultContext fc{pending.execContext, pending.execPriority,
                          pending.execBackground, pending.instruction};
          raiseFault(sender, fc, Fault::Send, pending.op0Val, pending.rsVal,
                     true);
          ++stats_.totalEvents;
          if (!sender.catastrophe) {
            wakeNode(pending.senderNode);
          }
        }
      }
    }

    ++stats_.activeEpochs;
    stats_.sleepingNodeSkips += (nodes.size() - activeCount);
    return true;
  }

  void recomputeRetiredStats() {
    std::uint64_t total = 0;
    for (const Node& node : nodes) total += node.retired;
    stats_.retiredInstructions = total;
  }
};

FastMachine::FastMachine(std::size_t nodeCount, std::size_t threads,
                         std::size_t quantum)
    : impl_(std::make_unique<Impl>(nodeCount, threads, quantum)) {}

FastMachine::~FastMachine() = default;
FastMachine::FastMachine(FastMachine&&) noexcept = default;
FastMachine& FastMachine::operator=(FastMachine&&) noexcept = default;

void FastMachine::reset() { impl_->reset(); }

void FastMachine::loaderWrite(std::size_t node, std::uint32_t addressValue,
                              Word value) {
  Impl::checkAddress(addressValue);
  Impl::Node& target = impl_->nodes.at(node);
  impl_->writeNodeMemory(target, addressValue, value,
                         impl_->stats_.decodedPageInvalidations);
  impl_->wakeNode(node);
}

void FastMachine::writeCommonWord(std::uint32_t addressValue, Word value) {
  impl_->writeCommonWord(addressValue, value);
}

Word FastMachine::readMemory(std::size_t node,
                             std::uint32_t addressValue) const {
  Impl::checkAddress(addressValue);
  return impl_->nodes.at(node).readMem(addressValue);
}

void FastMachine::writeMemory(std::size_t node, std::uint32_t addressValue,
                              Word value) {
  Impl::checkAddress(addressValue);
  Impl::Node& target = impl_->nodes.at(node);
  impl_->writeNodeMemory(target, addressValue, value,
                         impl_->stats_.decodedPageInvalidations);
  impl_->wakeNode(node);
}

void FastMachine::setExternalInterrupt(std::size_t node, bool asserted) {
  Impl::Node& target = impl_->nodes.at(node);
  target.externalInterrupt = asserted;
  if (asserted) {
    impl_->wakeNode(node);
  }
}

void FastMachine::setDramError(std::size_t node, bool enabled,
                               std::uint32_t addressValue) {
  Impl::Node& target = impl_->nodes.at(node);
  target.dramErrorEnabled = enabled;
  target.dramErrorAddress = addressValue & kAddressMask;
  if (enabled) {
    impl_->wakeNode(node);
  }
}

bool FastMachine::stepEpoch(std::size_t quantumOverride) {
  const std::size_t q = quantumOverride > 0 ? quantumOverride : impl_->quantum_;
  const bool ran = impl_->runEpoch(q);
  impl_->recomputeRetiredStats();
  return ran;
}

void FastMachine::run(std::uint64_t maximumEvents) {
  const std::uint64_t startEvents = impl_->stats_.totalEvents;
  const std::uint64_t limit =
      (maximumEvents > ~startEvents) ? ~std::uint64_t{0}
                                     : startEvents + maximumEvents;
  while (impl_->stats_.totalEvents < limit && !impl_->activeWorklist_.empty()) {
    const std::uint64_t remaining = limit - impl_->stats_.totalEvents;
    const std::size_t active = impl_->activeWorklist_.size();
    std::size_t epochQ = impl_->quantum_;
    if (remaining < static_cast<std::uint64_t>(active) * epochQ) {
      epochQ = static_cast<std::size_t>(
          std::max<std::uint64_t>(1u, remaining / active));
    }
    if (!impl_->runEpoch(epochQ)) break;
  }
  impl_->recomputeRetiredStats();
}

bool FastMachine::runUntil(std::uint64_t maximumEvents,
                           const std::function<bool()>& stopPredicate) {
  if (stopPredicate && stopPredicate()) {
    impl_->recomputeRetiredStats();
    return true;
  }
  const std::uint64_t startEvents = impl_->stats_.totalEvents;
  const std::uint64_t limit =
      (maximumEvents > ~startEvents) ? ~std::uint64_t{0}
                                     : startEvents + maximumEvents;
  while (impl_->stats_.totalEvents < limit && !impl_->activeWorklist_.empty()) {
    const std::uint64_t remaining = limit - impl_->stats_.totalEvents;
    const std::size_t active = impl_->activeWorklist_.size();
    std::size_t epochQ = impl_->quantum_;
    if (remaining < static_cast<std::uint64_t>(active) * epochQ) {
      epochQ = static_cast<std::size_t>(
          std::max<std::uint64_t>(1u, remaining / active));
    }
    if (!impl_->runEpoch(epochQ)) break;
    if (stopPredicate && stopPredicate()) {
      impl_->recomputeRetiredStats();
      return true;
    }
  }
  impl_->recomputeRetiredStats();
  return stopPredicate ? stopPredicate() : false;
}

std::size_t FastMachine::nodeCount() const { return impl_->nodes.size(); }
std::size_t FastMachine::threadCount() const { return impl_->threadCount_; }
std::size_t FastMachine::quantum() const { return impl_->quantum_; }

bool FastMachine::isSleeping(std::size_t node) const {
  return impl_->nodes.at(node).sleeping;
}

std::size_t FastMachine::activeNodeCount() const {
  return impl_->activeWorklist_.size();
}

NodeView FastMachine::view(std::size_t nodeIndex) const {
  const Impl::Node& node = impl_->nodes.at(nodeIndex);
  const std::size_t ctx = Impl::currentContext(node);
  NodeView result;
  for (std::size_t index = 0; index < kContexts; ++index) {
    result.contexts[index].registers = node.context[index].r;
    result.contexts[index].addresses = node.context[index].a;
    result.contexts[index].ip = node.context[index].ip;
    result.contexts[index].faultIp = node.context[index].fip;
  }
  result.identifiers = node.id;
  result.faultInstructions = node.fir;
  result.faultOperand0 = node.fop0;
  result.faultOperand1 = node.fop1;
  result.queueBaseMask = node.qbm;
  result.queueHeadLength = node.qhl;
  result.queueAddressing = node.queueAddressing;
  result.activeMessage = node.activeMessage;
  result.tableBaseMask = node.tbm;
  result.memoryAddress = node.mar;
  result.registers = node.context[ctx].r;
  result.addresses = node.context[ctx].a;
  result.ip = node.context[ctx].ip;
  result.nodeNumber = node.nnr;
  result.lastFault = static_cast<std::uint8_t>(node.lastFault);
  result.retiredInstructions = node.retired;
  result.background = node.background;
  result.priority = node.priority;
  result.interruptMask = node.interruptMask;
  result.unchecked = unchecked(result.ip);
  result.faultMode = faultMode(result.ip);
  result.catastrophe = node.catastrophe;
  result.sleeping = node.sleeping;
  for (std::size_t prio = 0; prio < kPriorities; ++prio) {
    result.queuePending[prio] = Impl::queuePending(node, prio != 0);
    result.queueFull[prio] = Impl::queueFull(node, prio != 0);
  }
  return result;
}

RunStats FastMachine::stats() const {
  impl_->recomputeRetiredStats();
  return impl_->stats_;
}

}  // namespace fastsim
}  // namespace jmachine
