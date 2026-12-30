// Helpers for H.264 Annex-B data: NAL units separated by 00 00 01 or 00 00 00 01.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace annexb {

enum NalType : uint8_t { kIdr = 5, kSps = 7, kPps = 8, kAud = 9 };

struct Nal {
  size_t begin = 0;  // offset of the start code
  size_t end = 0;    // one past the last byte
  uint8_t type = 0;
};

inline std::vector<Nal> split(const uint8_t* p, size_t n) {
  std::vector<Nal> nals;
  for (size_t i = 0; i + 3 < n;) {
    if (p[i] != 0 || p[i + 1] != 0 || p[i + 2] != 1) {
      ++i;
      continue;
    }
    const size_t begin = i > 0 && p[i - 1] == 0 ? i - 1 : i;
    if (!nals.empty()) nals.back().end = begin;
    nals.push_back({begin, n, static_cast<uint8_t>(p[i + 3] & 0x1F)});
    i += 4;
  }
  return nals;
}

// Remembers the stream's SPS and PPS and makes sure every keyframe carries them.
class ParameterSets {
 public:
  // Takes the parameter sets out of an encoder's sequence header.
  void set(const uint8_t* p, size_t n) { learn(p, split(p, n)); }

  // Returns true if `data` is a keyframe, adding SPS and PPS to it when they are missing.
  bool prepare(std::vector<uint8_t>& data) {
    const std::vector<Nal> nals = split(data.data(), data.size());
    learn(data.data(), nals);
    bool idr = false, sps = false, pps = false;
    for (const Nal& nal : nals) {
      idr = idr || nal.type == kIdr;
      sps = sps || nal.type == kSps;
      pps = pps || nal.type == kPps;
    }
    if (!idr) return false;
    if (!sps || !pps) {
      std::vector<uint8_t> missing;
      if (!sps) missing.insert(missing.end(), sps_.begin(), sps_.end());
      if (!pps) missing.insert(missing.end(), pps_.begin(), pps_.end());
      // An access unit delimiter has to stay first, and a PPS has to follow its SPS.
      size_t at = 0;
      for (const Nal& nal : nals) {
        if (nal.type == kAud || (nal.type == kSps && !pps)) at = nal.end;
      }
      data.insert(data.begin() + static_cast<std::ptrdiff_t>(at), missing.begin(), missing.end());
    }
    return true;
  }

  bool complete() const { return !sps_.empty() && !pps_.empty(); }

 private:
  void learn(const uint8_t* p, const std::vector<Nal>& nals) {
    bool newSps = false, newPps = false;
    for (const Nal& nal : nals) {
      if (nal.type != kSps && nal.type != kPps) continue;
      std::vector<uint8_t>& store = nal.type == kSps ? sps_ : pps_;
      bool& fresh = nal.type == kSps ? newSps : newPps;
      if (!fresh) store.clear();
      fresh = true;
      store.insert(store.end(), p + nal.begin, p + nal.end);
    }
  }

  std::vector<uint8_t> sps_, pps_;
};

}  // namespace annexb
