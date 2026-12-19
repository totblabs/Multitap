#pragma once
// office-rate-v1: how much a tile packet, and a run of them, may put on the link at once at an automatic rate.
//
// A settled page may be sent losslessly in one go of 256 KB (lossless_tile_source.hpp, packetBytes). The UDP sender
// holds 0.31 s of the target (udp_media.hpp, queueFactor) and refuses the picture after that: under 7 Mbps one such
// packet filled it by itself, the pictures behind it were dropped for a key frame, and that happened at every page
// (udp_rate_loop_test.cpp, "office work": 200 key frames in ten minutes at the floor of the rate, none so). So a
// packet is at most a tenth of a second of the target and the bucket a quarter. From 21 Mbps on both are the 256 KB
// they always were.
#include <algorithm>
#include <cstddef>

namespace host {
inline constexpr size_t tilePacketLeast = 32 * 1024, tileBucketLeast = 64 * 1024;
// `link`: the target in bytes a second. `most`: the settings' own packet size.
inline size_t tilePacketLimit(size_t link, size_t most) { return std::clamp(link / 10, std::min(tilePacketLeast, most), most); }
inline size_t tileBucketLimit(size_t link, size_t most) { return std::clamp(link / 4, std::min(tileBucketLeast, most), most); }
}
