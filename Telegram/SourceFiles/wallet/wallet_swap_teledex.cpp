/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap_teledex.h"

namespace Wallet::Teledex {
namespace {

using Gram::CellKit::Builder;

void StoreSwap(Builder &builder, const SwapArgs &args) {
	// swapInfo: ExactInSwap$0
	builder.storeBit(false);
	builder.storeCoins(args.minAmountOut);
	builder.storeMaybeRef(SwapStepCell(args.next, 0));
	// parameters
	builder.storeUint(args.timeout, 32);
	builder.storeMaybeRef(nullptr); // payloadOnSuccess
	builder.storeMaybeRef(nullptr); // payloadOnFailure
}

void StoreSwapRequest(Builder &builder, const SwapArgs &args) {
	builder.storeAddress(args.pool);
	builder.storeAddress(args.receiver); // addr_none = the sender
	StoreSwap(builder, args);
}

[[nodiscard]] uint64_t Hops(const SwapArgs &args) {
	return uint64_t(args.next.size());
}

} // namespace

CellPtr SwapStepCell(const std::vector<Step> &steps, size_t from) {
	if (from >= steps.size()) {
		return nullptr;
	}
	return Builder()
		.storeAddress(steps[from].pool)
		.storeCoins(steps[from].minAmountOut)
		.storeMaybeRef(SwapStepCell(steps, from + 1))
		.endCell();
}

CellPtr SwapRequestCell(const SwapArgs &args) {
	auto builder = Builder();
	StoreSwapRequest(builder, args);
	return builder.endCell();
}

CellPtr SwapRequestTonBody(const BigUint &amount, const SwapArgs &args) {
	return Builder()
		.storeUint(kSwapRequestTon, 32)
		.storeCoins(amount)
		.storeRef(SwapRequestCell(args))
		.endCell();
}

OutMessage TonSwap(
		const Address &tonVault,
		const BigUint &amount,
		const SwapArgs &args) {
	return {
		.to = tonVault,
		.value = amount
			.add(BigUint(kTonSwapGas))
			.add(BigUint(kHopGas * Hops(args))),
		.body = SwapRequestTonBody(amount, args),
	};
}

CellPtr SwapRequestActionCell(const SwapArgs &args) {
	auto builder = Builder();
	builder.storeUint(kSwapRequestAction, 32);
	StoreSwapRequest(builder, args);
	return builder.endCell();
}

CellPtr JettonSwapTransferBody(
		const BigUint &amount,
		const Address &jettonVault,
		const Address &user,
		const SwapArgs &args,
		uint64_t queryId) {
	return Builder()
		.storeUint(kJettonTransfer, 32)
		.storeUint(queryId, 64)
		.storeCoins(amount)
		.storeAddress(jettonVault)  // destination
		.storeAddress(user)         // response destination
		.storeBit(false)            // no custom payload
		.storeCoins(kJettonSwapForward + kHopGas * Hops(args))
		.storeMaybeRef(SwapRequestActionCell(args)) // Either: ^Cell
		.endCell();
}

OutMessage JettonSwap(
		const Address &userJettonWallet,
		const Address &jettonVault,
		const Address &user,
		const BigUint &amount,
		const SwapArgs &args) {
	return {
		.to = userJettonWallet,
		.value = BigUint(kJettonSwapGas + kHopGas * Hops(args)),
		.body = JettonSwapTransferBody(amount, jettonVault, user, args),
	};
}

} // namespace Wallet::Teledex
