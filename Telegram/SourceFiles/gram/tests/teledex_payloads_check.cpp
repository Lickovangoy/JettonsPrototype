/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
// Gram fork: standalone check of the Teledex swap messages against cell
// hashes produced by the Tolk contracts' own structs (acton script building
// SwapRequestTon / SwapRequestAction / AskToTransfer from
// contracts/common/messages.tolk with the same arguments).
//
// Not part of the client build:
//   g++ -std=c++20 -I Telegram/SourceFiles \
//     Telegram/SourceFiles/gram/tests/teledex_payloads_check.cpp \
//     Telegram/SourceFiles/wallet/wallet_swap_teledex.cpp \
//     Telegram/SourceFiles/gram/gram_cell.cpp -o teledex_check && ./teledex_check

#include "wallet/wallet_swap_teledex.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

using namespace Gram::CellKit;
using namespace Wallet::Teledex;

struct Sha256 {
	uint32_t h[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
	};
	std::vector<uint8_t> buffer;
	uint64_t length = 0;

	static uint32_t Rotr(uint32_t x, int n) {
		return (x >> n) | (x << (32 - n));
	}
	void block(const uint8_t *p) {
		static const uint32_t k[64] = {
			0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
			0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
			0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
			0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
			0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
			0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
			0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
			0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
			0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
			0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
			0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
			0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
			0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
		};
		uint32_t w[64];
		for (int i = 0; i < 16; ++i) {
			w[i] = (uint32_t(p[4 * i]) << 24) | (uint32_t(p[4 * i + 1]) << 16)
				| (uint32_t(p[4 * i + 2]) << 8) | uint32_t(p[4 * i + 3]);
		}
		for (int i = 16; i < 64; ++i) {
			const auto s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18)
				^ (w[i - 15] >> 3);
			const auto s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19)
				^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		auto a = h[0], b = h[1], c = h[2], d = h[3];
		auto e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; ++i) {
			const auto S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
			const auto ch = (e & f) ^ (~e & g);
			const auto t1 = hh + S1 + ch + k[i] + w[i];
			const auto S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
			const auto maj = (a & b) ^ (a & c) ^ (b & c);
			const auto t2 = S0 + maj;
			hh = g; g = f; f = e; e = d + t1;
			d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d;
		h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	std::array<uint8_t, 32> digest(const std::vector<uint8_t> &data) {
		auto msg = data;
		const auto bits = uint64_t(data.size()) * 8;
		msg.push_back(0x80);
		while (msg.size() % 64 != 56) {
			msg.push_back(0);
		}
		for (int i = 7; i >= 0; --i) {
			msg.push_back(uint8_t(bits >> (8 * i)));
		}
		for (size_t i = 0; i < msg.size(); i += 64) {
			block(msg.data() + i);
		}
		auto out = std::array<uint8_t, 32>();
		for (int i = 0; i < 8; ++i) {
			out[4 * i] = uint8_t(h[i] >> 24);
			out[4 * i + 1] = uint8_t(h[i] >> 16);
			out[4 * i + 2] = uint8_t(h[i] >> 8);
			out[4 * i + 3] = uint8_t(h[i]);
		}
		return out;
	}
};

struct Hashed {
	std::array<uint8_t, 32> hash;
	int depth = 0;
};

// Representation hash of an ordinary cell (level 0).
Hashed HashCell(const CellPtr &cell) {
	auto children = std::vector<Hashed>();
	auto depth = 0;
	for (const auto &ref : cell->refs) {
		children.push_back(HashCell(ref));
		depth = std::max(depth, children.back().depth + 1);
	}
	auto repr = std::vector<uint8_t>();
	repr.push_back(uint8_t(cell->refs.size()));
	repr.push_back(uint8_t((cell->bits / 8) + ((cell->bits + 7) / 8)));
	auto data = std::vector<uint8_t>(
		cell->data.begin(),
		cell->data.begin() + (cell->bits + 7) / 8);
	if (cell->bits % 8) {
		data.back() |= uint8_t(1 << (7 - (cell->bits % 8)));
	}
	repr.insert(repr.end(), data.begin(), data.end());
	for (const auto &child : children) {
		repr.push_back(uint8_t(child.depth >> 8));
		repr.push_back(uint8_t(child.depth));
	}
	for (const auto &child : children) {
		repr.insert(repr.end(), child.hash.begin(), child.hash.end());
	}
	return { Sha256().digest(repr), depth };
}

std::string Hex(const std::array<uint8_t, 32> &bytes) {
	static const char digits[] = "0123456789abcdef";
	auto result = std::string();
	for (const auto byte : bytes) {
		result += digits[byte >> 4];
		result += digits[byte & 15];
	}
	return result;
}

Address Filled(uint8_t byte) {
	auto result = Address();
	result.hash.fill(byte);
	return result;
}

int Check(const char *name, const CellPtr &cell, const char *expected) {
	const auto got = Hex(HashCell(cell).hash);
	const auto ok = (got == expected);
	std::printf("%s %s\n  got      %s\n  expected %s\n",
		ok ? "PASS" : "FAIL",
		name,
		got.c_str(),
		expected);
	return ok ? 0 : 1;
}

} // namespace

int main() {
	const auto pool = Filled(0x11);
	const auto user = Filled(0x22);
	const auto vault = Filled(0x33);
	const auto pool2 = Filled(0x44);
	constexpr auto kTimeout = uint32_t(1767225600);

	auto failed = 0;

	// GRAM -> X, single hop, receiver = sender (addr_none).
	failed += Check(
		"SwapRequestTon",
		SwapRequestTonBody(BigUint(uint64_t(1'000'000'000)), SwapArgs{
			.pool = pool,
			.minAmountOut = BigUint(uint64_t(123456789)),
			.timeout = kTimeout,
		}),
		"3647be6137fce14aee0bcd4ed6d85dc82c0eea1798097c47b85391076f7b6cf6");

	// Jetton -> X -> Y, multihop, explicit receiver.
	const auto multihop = SwapArgs{
		.pool = pool,
		.minAmountOut = BigUint(uint64_t(5000)),
		.next = { Step{ .pool = pool2, .minAmountOut = BigUint(uint64_t(777)) } },
		.receiver = user,
		.timeout = kTimeout,
	};
	failed += Check(
		"SwapRequestAction",
		SwapRequestActionCell(multihop),
		"5658c8c111222a93e03e38144ab951eafd2e1d76e9921f2f6d83295f30a51232");

	// The reference transfer forwards 0.11 GRAM: the client's forward for a
	// one-extra-hop route (kJettonSwapForward + kHopGas).
	failed += Check(
		"JettonTransfer",
		JettonSwapTransferBody(
			BigUint(uint64_t(42'000'000'000)),
			vault,
			user,
			multihop),
		"763dac5197cc1f2d0b410f3d52d255f0b08f13522b574d0ce05549060484b49c");

	return failed ? 1 : 0;
}
