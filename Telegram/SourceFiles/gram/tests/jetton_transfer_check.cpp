/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
// Standalone offline checks. No keys, RPC calls or signing.
#include "wallet/wallet_swap_payloads.h"

#include <cassert>
#include <cstdio>

int main() {
	using namespace Gram::CellKit;
	const auto wallet = Address{ .hash = { 1 } };
	const auto owner = Address{ .hash = { 2 } };
	const auto destination = Address{ .hash = { 3 } };
	const auto usdt = "EQCxE6mUtQJKFnGfaROTKOt1lZbDiiX1kCixRv7Nw2Id_sDs";
	assert(ParseAddress(usdt));
	assert(FormatAddress(*ParseAddress(usdt), true) == usdt);
	assert(!ParseAddress(std::string(usdt).replace(47, 1, "X")));
	assert(!BigUint::FromAmount("0.0000001", 6));
	assert(BigUint::FromAmount("0,000001", 6) == BigUint(1));
	assert(BigUint::FromAmount("2.5", 6) == BigUint(2500000));
	assert(BigUint::FromAmount("107690000", 9)->toDecimal()
		== "107690000000000000");
	for (const auto text : { "1", "2500000", "107690000000000000",
			"1329227995784915872903807060280344575" }) {
		const auto units = *BigUint::FromDecimal(text);
		const auto msg = Wallet::SwapPayloads::Transfer(
			wallet, owner, destination, units, 123);
		assert(msg.to == wallet);
		assert(msg.value == BigUint(100000000));
		const auto cell = ParseBoc(SerializeBoc(msg.body));
		assert(cell && cell->refs.empty());
		auto slice = Slice(cell);
		assert(slice.loadUint(32) == 0x0f8a7ea5);
		assert(slice.loadUint(64) == 123);
		assert(slice.loadCoins() == units);
		assert(slice.loadAddress().value().value() == destination);
		assert(slice.loadAddress().value().value() == owner);
		assert(slice.loadUint(1) == 0);
		assert(slice.loadCoins() == BigUint(1));
		assert(slice.loadUint(1) == 0);
		assert(slice.remainingBits() == 0);
	}
	std::puts("Jetton transfer checks passed.");
}
