/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// gram fork: hover card for jetton addresses (TonAddress entities) and
// cashtags in message texts. Price, period change, a medium chart with
// 24h / 7d / 30d ranges, market cap and Buy / Sell that open the wallet swap.

#include "ui/click_handler.h"
#include "ui/text/text_entity.h"

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView {

// From Element::clickHandlerActiveChanged for every message text link.
// Ignores anything that is not a TonAddress / Cashtag handler.
void TokenCardLinkHover(
	not_null<Main::Session*> session,
	const ClickHandlerPtr &handler,
	bool active);

// TonAddressClickHandler: a jetton master opens the swap (buy), anything
// else falls back to `fallback` (the wallet's ordinary address handling).
void TokenCardAddressClick(
	not_null<Window::SessionController*> controller,
	const QString &address,
	Fn<void()> fallback);

// CashtagClickHandler: resolves the ticker (local cache, then the search
// over all jettons) and opens the swap GRAM -> token; `fallback` (the
// ordinary cashtag search) when nothing matches.
void TokenCardCashtagClick(
	not_null<Window::SessionController*> controller,
	const QString &tag,
	Fn<void()> fallback);

// The server marks only $UPPER cashtags; adds $lower / $Mixed ones
// (1..10 latin letters/digits starting with a letter) outside other
// entities, so they render and click like ordinary cashtags.
[[nodiscard]] TextWithEntities AddClientCashtags(TextWithEntities text);

} // namespace HistoryView
