/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: Teledex swap messages.
//
// Plain C++ on top of gram_cell, so the layouts can be checked bit for bit
// against the Tolk contracts outside the client build. TL-B (Tolk structs
// from contracts/common/messages.tolk):
//
//   swap_step$_ pool:MsgAddressInt minAmountOut:Coins
//       nextStep:(Maybe ^SwapStep) = SwapStep;
//   exact_in$0 minAmountOut:Coins nextStep:(Maybe ^SwapStep) = SwapInfo;
//   exact_out$1 cashbackAddress:MsgAddress exactOutAmount:Coins = SwapInfo;
//   params$_ timeout:uint32 payloadOnSuccess:(Maybe ^Cell)
//       payloadOnFailure:(Maybe ^Cell) = SwapParameters;
//   swap$_ swapInfo:SwapInfo parameters:SwapParameters = Swap;
//   request$_ pool:MsgAddressInt receiver:MsgAddress swap:Swap = SwapRequest;
//   swap_request_ton#698cba08 amount:Coins action:^SwapRequest = Msg;
//   swap_request_action#bfa68001 request:SwapRequest = JettonVaultAction;
//
// Tolk `address?` is MsgAddress: addr_none$00 for null, no Maybe bit.
// Jetton swaps are TEP-74 transfers to the jetton vault with the action in
// forward_payload as (Either Cell ^Cell); we use the ^Cell form.

#include "gram/gram_cell.h"

#include <optional>
#include <vector>

namespace Wallet::Teledex {

using Gram::CellKit::Address;
using Gram::CellKit::BigUint;
using Gram::CellKit::CellPtr;

inline constexpr auto kSwapRequestTon = uint32_t(0x698CBA08);
inline constexpr auto kSwapRequestAction = uint32_t(0xBFA68001);
inline constexpr auto kJettonTransfer = uint32_t(0x0F8A7EA5);

// Gas attached beyond the swapped amount, nanograms, as recommended for the
// deployed contracts. Everything unused comes back to the user (TON vault
// payout carries the rest, jetton payouts return it as excesses). Each
// further multihop hop adds kHopGas.
inline constexpr auto kTonSwapGas = uint64_t(100'000'000);
inline constexpr auto kJettonSwapForward = uint64_t(100'000'000);
inline constexpr auto kJettonSwapGas = uint64_t(150'000'000);
inline constexpr auto kHopGas = uint64_t(10'000'000);

struct Step {
	Address pool;
	BigUint minAmountOut;
};

struct SwapArgs {
	// The first pool and its minimum out (exactIn).
	Address pool;
	BigUint minAmountOut;
	// Further pools of a multihop route, in order.
	std::vector<Step> next;
	// std::nullopt: the asset sender receives the result.
	std::optional<Address> receiver;
	uint32_t timeout = 0; // absolute unix time, 0 = none
};

struct OutMessage {
	Address to;
	BigUint value;
	CellPtr body;
};

[[nodiscard]] CellPtr SwapStepCell(const std::vector<Step> &steps, size_t from);
[[nodiscard]] CellPtr SwapRequestCell(const SwapArgs &args);

// GRAM -> X: to the TON vault.
[[nodiscard]] CellPtr SwapRequestTonBody(
	const BigUint &amount,
	const SwapArgs &args);
[[nodiscard]] OutMessage TonSwap(
	const Address &tonVault,
	const BigUint &amount,
	const SwapArgs &args);

// Jetton -> X: TEP-74 transfer from the user's jetton wallet to the vault.
[[nodiscard]] CellPtr SwapRequestActionCell(const SwapArgs &args);
[[nodiscard]] CellPtr JettonSwapTransferBody(
	const BigUint &amount,
	const Address &jettonVault,
	const Address &user,
	const SwapArgs &args,
	uint64_t queryId = 0);
[[nodiscard]] OutMessage JettonSwap(
	const Address &userJettonWallet,
	const Address &jettonVault,
	const Address &user,
	const BigUint &amount,
	const SwapArgs &args);

} // namespace Wallet::Teledex
