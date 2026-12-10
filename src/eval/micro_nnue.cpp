// Feature-dense micro-NNUE evaluation.
//
// The 934-input / 64-hidden / 8-bucket network and feature map are based on
// Sable's MIT-licensed distilled evaluation network (see licenses/SABLE_LICENSE).
// This implementation is independent C++20: exact sparse feature extraction,
// AVX2 integer accumulation, and a lock-free direct-mapped evaluation cache.

#include "eval/micro_nnue.hpp"
#include "eval/micro_net_weights.hpp"
#include "board/bitboard.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <immintrin.h>

namespace ah {

namespace {

constexpr int H = 64;
constexpr int BUCKETS = 8;
constexpr int MAX_F = 96;

constexpr int PSQ = 0;       // 768: (relative color, piece, square)
constexpr int MOB = 768;     // 96: (relative color, N/B/R/Q, mobility 0..11)
constexpr int PASSED = 864;  // 16: (relative color, relative rank)
constexpr int ISOLATED = 880;
constexpr int DOUBLED = 888;
constexpr int ROOK_OPEN = 896;
constexpr int ROOK_SEMI = 902;
constexpr int PAIR = 908;
constexpr int KING_ATT = 910;
constexpr int SHELTER = 926;
constexpr int INPUTS = 934;

constexpr int QA = 127;
constexpr int QB = 64;
constexpr int SCALE = 400;
constexpr uint32_t MAGIC = 0x334c4253; // "SBL3" little-endian

struct MicroNet {
  std::array<int8_t, INPUTS * H> ftW{};
  std::array<int16_t, H> ftB{};
  std::array<int8_t, BUCKETS * 2 * H> outW{};
  std::array<int32_t, BUCKETS> outB{};
  bool loaded = false;
};

uint32_t rd32(const unsigned char* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

uint16_t rd16(const unsigned char* p) {
  return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

MicroNet load_micro_net() {
  using namespace micro_weights;
  MicroNet n;
  constexpr size_t need = 16 + INPUTS * H + 2 * H + BUCKETS * 2 * H + BUCKETS * 4;
  static_assert(sizeof(kNetBin) >= need);
  if (rd32(kNetBin) != MAGIC || rd32(kNetBin + 4) != INPUTS ||
      rd32(kNetBin + 8) != H || rd32(kNetBin + 12) != BUCKETS)
    return n;

  size_t o = 16;
  for (size_t i = 0; i < n.ftW.size(); ++i)
    n.ftW[i] = static_cast<int8_t>(kNetBin[o + i]);
  o += n.ftW.size();
  for (size_t i = 0; i < n.ftB.size(); ++i)
    n.ftB[i] = static_cast<int16_t>(rd16(kNetBin + o + 2 * i));
  o += 2 * n.ftB.size();
  for (size_t i = 0; i < n.outW.size(); ++i)
    n.outW[i] = static_cast<int8_t>(kNetBin[o + i]);
  o += n.outW.size();
  for (size_t i = 0; i < n.outB.size(); ++i)
    n.outB[i] = static_cast<int32_t>(rd32(kNetBin + o + 4 * i));
  n.loaded = true;
  return n;
}

const MicroNet& micro_net() {
  static const MicroNet n = load_micro_net();
  return n;
}

inline Bitboard nfill(Bitboard b) {
  b |= b << 8;
  b |= b << 16;
  b |= b << 32;
  return b;
}

inline Bitboard sfill(Bitboard b) {
  b |= b >> 8;
  b |= b >> 16;
  b |= b >> 32;
  return b;
}

inline Bitboard file_fill(Bitboard b) { return nfill(b) | sfill(b); }
inline Bitboard east_fill(Bitboard b) { return (b & ~file_bb(FILE_H)) << 1; }
inline Bitboard west_fill(Bitboard b) { return (b & ~file_bb(FILE_A)) >> 1; }

int features_both(const Position& pos, Color persp,
                  std::array<uint16_t, MAX_F>& a,
                  std::array<uint16_t, MAX_F>& b) {
  int n = 0;
  const Bitboard occ = pos.pieces();

  const Square wksq = pos.king_square(WHITE);
  const Square bksq = pos.king_square(BLACK);
  const Bitboard zone[COLOR_NB] = {
    Bitboards::PseudoAttacks[KING][wksq] | square_bb(wksq),
    Bitboards::PseudoAttacks[KING][bksq] | square_bb(bksq)
  };
  int attackers[COLOR_NB] = {};

  for (int ci = 0; ci < COLOR_NB; ++ci) {
    const Color c = Color(ci);
    const int ra = c == persp ? 0 : 1;
    const int rb = 1 - ra;
    const Color them = ~c;
    const Bitboard ourPawns = pos.pieces(c, PAWN);
    const Bitboard theirPawns = pos.pieces(them, PAWN);
    const Bitboard theirZone = zone[them];
    int theirAttackers = 0;

    auto put = [&](int base, int stride, int v) {
      if (n < MAX_F) {
        a[n] = uint16_t(base + ra * stride + v);
        b[n] = uint16_t(base + rb * stride + v);
        ++n;
      }
    };

    for (int pt = 0; pt < 6; ++pt) {
      Bitboard bb = pos.pieces(c, PieceType(pt + PAWN));
      while (bb) {
        const Square sq = pop_lsb(bb);
        const Square sa = persp == WHITE ? sq : Square(sq ^ 56);
        const Square sb = persp == WHITE ? Square(sq ^ 56) : sq;
        if (n < MAX_F) {
          a[n] = uint16_t(PSQ + (ra * 6 + pt) * 64 + int(sa));
          b[n] = uint16_t(PSQ + (rb * 6 + pt) * 64 + int(sb));
          ++n;
        }
      }
    }

    constexpr PieceType mobileTypes[4] = {KNIGHT, BISHOP, ROOK, QUEEN};
    for (int pi = 0; pi < 4; ++pi) {
      const PieceType pt = mobileTypes[pi];
      Bitboard bb = pos.pieces(c, pt);
      while (bb) {
        const Square sq = pop_lsb(bb);
        const Bitboard att = attacks_bb(pt, sq, occ);
        const int mobility = std::min(11, popcount(att & ~pos.pieces(c)));
        put(MOB, 4 * 12, pi * 12 + mobility);
        if (att & theirZone) ++theirAttackers;
      }
    }
    attackers[them] = theirAttackers;

    const Bitboard ourFiles = file_fill(ourPawns);
    const int isolated = popcount(ourPawns & ~(west_fill(ourFiles) | east_fill(ourFiles)));
    const int doubled = popcount(ourPawns & (nfill(ourPawns << 8) | sfill(ourPawns >> 8)));

    const Bitboard blockers = theirPawns | west_fill(theirPawns) | east_fill(theirPawns);
    const Bitboard stopped = c == WHITE ? sfill(blockers >> 8) : nfill(blockers << 8);
    Bitboard passed = ourPawns & ~stopped;
    while (passed) {
      const Square sq = pop_lsb(passed);
      const int relRank = c == WHITE ? int(rank_of(sq)) : 7 - int(rank_of(sq));
      put(PASSED, 8, relRank);
    }
    put(ISOLATED, 4, std::min(3, isolated));
    put(DOUBLED, 4, std::min(3, doubled));

    int open = 0;
    int semi = 0;
    Bitboard rooks = pos.pieces(c, ROOK);
    while (rooks) {
      const Square sq = pop_lsb(rooks);
      const Bitboard fb = file_bb(file_of(sq));
      if (!(ourPawns & fb)) {
        if (!(theirPawns & fb)) ++open;
        else ++semi;
      }
    }
    put(ROOK_OPEN, 3, std::min(2, open));
    put(ROOK_SEMI, 3, std::min(2, semi));

    if (more_than_one(pos.pieces(c, BISHOP))) put(PAIR, 1, 0);
  }

  for (int ci = 0; ci < COLOR_NB; ++ci) {
    const Color c = Color(ci);
    const int ra = c == persp ? 0 : 1;
    const int rb = 1 - ra;
    if (n < MAX_F) {
      a[n] = uint16_t(KING_ATT + ra * 8 + std::min(7, attackers[ci]));
      b[n] = uint16_t(KING_ATT + rb * 8 + std::min(7, attackers[ci]));
      ++n;
    }
    const int shelter = std::min(3, popcount(zone[ci] & pos.pieces(c, PAWN)));
    if (n < MAX_F) {
      a[n] = uint16_t(SHELTER + ra * 4 + shelter);
      b[n] = uint16_t(SHELTER + rb * 4 + shelter);
      ++n;
    }
  }

  return n;
}

void accumulate_both(const MicroNet& net,
                     std::array<int16_t, H>& us,
                     std::array<int16_t, H>& them,
                     const std::array<uint16_t, MAX_F>& fu,
                     const std::array<uint16_t, MAX_F>& ft,
                     int count) {
#ifdef __AVX2__
  constexpr int V = H / 16;
  __m256i au[V], at[V];
  for (int j = 0; j < V; ++j) {
    au[j] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(net.ftB.data() + j * 16));
    at[j] = au[j];
  }
  for (int i = 0; i < count; ++i) {
    const int8_t* ra = net.ftW.data() + size_t(fu[i]) * H;
    const int8_t* rb = net.ftW.data() + size_t(ft[i]) * H;
    for (int j = 0; j < V; ++j) {
      const __m128i wa8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ra + j * 16));
      const __m128i wb8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rb + j * 16));
      au[j] = _mm256_add_epi16(au[j], _mm256_cvtepi8_epi16(wa8));
      at[j] = _mm256_add_epi16(at[j], _mm256_cvtepi8_epi16(wb8));
    }
  }
  for (int j = 0; j < V; ++j) {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(us.data() + j * 16), au[j]);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(them.data() + j * 16), at[j]);
  }
#else
  us = net.ftB;
  them = net.ftB;
  for (int i = 0; i < count; ++i) {
    const int ba = int(fu[i]) * H;
    const int bb = int(ft[i]) * H;
    for (int j = 0; j < H; ++j) {
      us[j] = int16_t(us[j] + net.ftW[ba + j]);
      them[j] = int16_t(them[j] + net.ftW[bb + j]);
    }
  }
#endif
}

inline int propagate(const std::array<int16_t, H>& acc, const int8_t* w) {
#ifdef __AVX2__
  const __m256i zero = _mm256_setzero_si256();
  const __m256i top = _mm256_set1_epi16(int16_t(QA));
  __m256i sums = _mm256_setzero_si256();
  for (int i = 0; i < H; i += 16) {
    const __m256i a16 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(acc.data() + i));
    const __m256i clipped = _mm256_min_epi16(_mm256_max_epi16(a16, zero), top);
    const __m128i w8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + i));
    const __m256i w16 = _mm256_cvtepi8_epi16(w8);
    sums = _mm256_add_epi32(sums, _mm256_madd_epi16(clipped, w16));
  }
  alignas(32) int32_t lanes[8];
  _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), sums);
  int total = 0;
  for (int v : lanes) total += v;
  return total;
#else
  int total = 0;
  for (int i = 0; i < H; ++i)
    total += std::clamp<int>(acc[i], 0, QA) * int(w[i]);
  return total;
#endif
}

constexpr int CACHE_BITS = 16;
constexpr size_t CACHE_SIZE = size_t(1) << CACHE_BITS;
std::array<std::atomic<uint64_t>, CACHE_SIZE> cache{};

inline uint64_t pack_cache(Key key, int score) {
  return (key & ~uint64_t(0xffff)) | uint64_t(uint16_t(static_cast<int16_t>(score)));
}

} // namespace

bool micro_nnue_ready() { return micro_net().loaded; }

Value evaluate_micro_nnue(const Position& pos) {
  const MicroNet& net = micro_net();
  if (!net.loaded) return VALUE_NONE;

  const Key key = pos.key();
  const size_t slot = size_t(key) & (CACHE_SIZE - 1);
  const uint64_t hit = cache[slot].load(std::memory_order_relaxed);
  if ((hit & ~uint64_t(0xffff)) == (key & ~uint64_t(0xffff)))
    return Value(static_cast<int16_t>(static_cast<uint16_t>(hit & 0xffff)));

  std::array<uint16_t, MAX_F> fu{};
  std::array<uint16_t, MAX_F> ft{};
  const int count = features_both(pos, pos.side_to_move(), fu, ft);

  std::array<int16_t, H> us{};
  std::array<int16_t, H> them{};
  accumulate_both(net, us, them, fu, ft, count);

  const int pieces = popcount(pos.pieces());
  const int bucket = std::min(((std::max(1, pieces) - 1) * BUCKETS) / 32, BUCKETS - 1);
  const int8_t* w = &net.outW[size_t(bucket) * 2 * H];
  const int out = propagate(us, w) + propagate(them, w + H) + net.outB[bucket];
  const int score = std::clamp(out * SCALE / (QA * QB), -20000, 20000);

  cache[slot].store(pack_cache(key, score), std::memory_order_relaxed);
  return Value(score);
}

} // namespace ah
