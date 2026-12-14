/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap_routes.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "wallet/wallet_api.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_swap_teledex.h"
#include "wallet/wallet_tokens_api.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>

#include <algorithm>
#include <utility>
#include <cmath>

namespace Wallet::Swap {
namespace {

using namespace Gram::CellKit;
using namespace SwapPayloads;

constexpr auto kStonApi = "https://api.ston.fi/v1/swap/simulate";
constexpr auto kStonNative = "EQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAM9c";
// The one router the v1 SDK class accepts.
constexpr auto kStonV1Router = "EQB3ncyBUTjZUA5EnFKR5_EnOMI9V1tTEAAPaiU71gc4TiUt";
constexpr auto kDeDustFactory = "EQBfBWT7X2BHg9tXAxzhz2aKiNTU1tpt5NsiK0uSDW_YAJ67";
constexpr auto kDeDustNativeVault
	= "EQDa4VOnTYlLvDJ0gZjNYm5PXfSmmtL6Vs6A_CZEtXCNICq_";
constexpr auto kDeadlineSeconds = 15 * 60;
// Teledex Factory on mainnet; empty until the contracts are deployed, which
// keeps the route off and hidden.
constexpr auto kTeledexFactory = "";
constexpr auto kTeledexDeadlineSeconds = 5 * 60;
constexpr auto kTeledexTestnetGetMethod
	= "https://testnet.toncenter.com/api/v3/runGetMethod";
// What stays after the 0.3% Teledex swap fee, for the price impact estimate.
constexpr auto kTeledexFeeKeep = 1. - 0.003;
constexpr auto kDeDustVolatile = 0;

[[nodiscard]] bool IsGram(const QString &master) {
	return master == QLatin1String(Tokens::kGramMaster);
}

[[nodiscard]] std::optional<Address> Parse(const QString &text) {
	return ParseAddress(text.toStdString());
}

[[nodiscard]] QString Format(const Address &address) {
	return QString::fromStdString(FormatAddress(address, true));
}

[[nodiscard]] QJsonObject SliceArg(const CellPtr &cell) {
	return QJsonObject{
		{ u"type"_q, u"slice"_q },
		{ u"value"_q, QString::fromStdString(BocBase64(cell)) },
	};
}

[[nodiscard]] QJsonObject NumArg(const BigUint &value) {
	auto hex = QString();
	if (value.isZero()) {
		hex = u"0"_q;
	} else {
		for (const auto byte : value.bytes()) {
			hex += QString::number(byte, 16).rightJustified(2, '0');
		}
		while (hex.size() > 1 && hex.startsWith('0')) {
			hex.remove(0, 1);
		}
	}
	return QJsonObject{
		{ u"type"_q, u"num"_q },
		{ u"value"_q, u"0x"_q + hex },
	};
}

[[nodiscard]] std::optional<Address> StackAddress(
		const QJsonArray &stack,
		int index) {
	if (index >= stack.size()) {
		return std::nullopt;
	}
	const auto item = stack.at(index).toObject();
	const auto cell = CellFromBase64(
		item.value(u"value"_q).toString().toStdString());
	return cell ? AddressFromCell(cell) : std::nullopt;
}

[[nodiscard]] std::optional<BigUint> StackNum(
		const QJsonArray &stack,
		int index) {
	if (index >= stack.size()) {
		return std::nullopt;
	}
	const auto item = stack.at(index).toObject();
	if (item.value(u"type"_q).toString() != u"num"_q) {
		return std::nullopt;
	}
	return BigUint::FromHex(item.value(u"value"_q).toString().toStdString());
}

// Signed get-method number ("-0x1" for true flags) as a double.
[[nodiscard]] std::optional<double> StackDouble(
		const QJsonArray &stack,
		int index) {
	if (index >= stack.size()) {
		return std::nullopt;
	}
	const auto item = stack.at(index).toObject();
	if (item.value(u"type"_q).toString() != u"num"_q) {
		return std::nullopt;
	}
	auto text = item.value(u"value"_q).toString().trimmed();
	auto negative = false;
	if (text.startsWith('-')) {
		negative = true;
		text = text.mid(1);
	}
	if (text.startsWith(u"0x"_q, Qt::CaseInsensitive)) {
		text = text.mid(2);
	}
	if (text.isEmpty()) {
		return std::nullopt;
	}
	auto result = 0.;
	for (const auto ch : text) {
		const auto c = ch.toLower().unicode();
		auto digit = 0;
		if (c >= '0' && c <= '9') {
			digit = c - '0';
		} else if (c >= 'a' && c <= 'f') {
			digit = c - 'a' + 10;
		} else {
			return std::nullopt;
		}
		result = result * 16. + digit;
	}
	return negative ? -result : result;
}

[[nodiscard]] bool StackTruthy(const QJsonArray &stack, int index) {
	const auto value = StackDouble(stack, index);
	return value && (*value != 0.);
}

[[nodiscard]] double ToDouble(const BigUint &value) {
	return QString::fromStdString(value.toDecimal()).toDouble();
}

[[nodiscard]] BigUint FromDouble(double value) {
	if (!(value > 0.)) {
		return BigUint();
	}
	const auto text = QString::number(std::floor(value), 'f', 0);
	return BigUint::FromDecimal(text.toStdString()).value_or(BigUint());
}

[[nodiscard]] CellPtr DeDustAsset(const QString &master) {
	if (IsGram(master)) {
		return DeDustNativeAsset();
	}
	const auto parsed = Parse(master);
	return parsed ? DeDustJettonAsset(*parsed) : nullptr;
}

} // namespace

QString VenueName(Venue venue) {
	switch (venue) {
	case Venue::StonV1: return u"STON.fi v1"_q;
	case Venue::StonV2: return u"STON.fi v2"_q;
	case Venue::DeDust: return u"DeDust"_q;
	case Venue::TopBlast: return u"TopBlast"_q;
	case Venue::Stonks: return u"Stonks"_q;
	case Venue::Teledex: return u"Teledex"_q;
	}
	Unexpected("Venue in VenueName.");
}

QString TeledexFactory() {
	const auto custom = qEnvironmentVariable("GRAM_TELEDEX_FACTORY").trimmed();
	const auto result = custom.isEmpty()
		? QString::fromLatin1(kTeledexFactory)
		: custom;
	return Parse(result) ? result : QString();
}

bool IsCurveVenue(Venue venue) {
	return (venue == Venue::TopBlast) || (venue == Venue::Stonks);
}

Router::Router(not_null<Main::Session*> session)
: _session(session)
, _api(std::make_unique<Wallet::Api>(session))
, _network(std::make_unique<QNetworkAccessManager>()) {
}

Router::~Router() = default;

void Router::runGet(
		const QString &address,
		const QString &method,
		QJsonArray stack,
		Fn<void(Stack)> done,
		Fn<void()> fail) {
	const auto body = QJsonDocument(QJsonObject{
		{ u"address"_q, address },
		{ u"method"_q, method },
		{ u"stack"_q, stack },
	}).toJson(QJsonDocument::Compact);
	_api->request({
		.post = true,
		.endpoint = u"/api/v3/runGetMethod"_q,
		.payload = body,
	}, crl::guard(this, [=](const QByteArray &json) {
		const auto document = QJsonDocument::fromJson(json);
		const auto object = document.object();
		if (!object.contains(u"exit_code"_q)
			|| object.value(u"exit_code"_q).toInt(-1) != 0) {
			if (fail) {
				fail();
			}
			return;
		}
		done(object.value(u"stack"_q).toArray());
	}), crl::guard(this, [=](const Gram::ApiError &) {
		if (fail) {
			fail();
		}
	}));
}

void Router::quote(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::vector<Quote>)> done) {
	const auto generation = ++_generation;
	struct Collected {
		std::vector<Quote> quotes;
		int waiting = 3;
	};
	const auto collected = std::make_shared<Collected>();
	const auto add = crl::guard(this, [=](std::optional<Quote> quote) {
		if (generation != _generation) {
			return;
		}
		if (quote && !quote->ask.isZero()) {
			collected->quotes.push_back(std::move(*quote));
		}
		if (--collected->waiting > 0) {
			return;
		}
		auto &list = collected->quotes;
		std::sort(begin(list), end(list), [](const Quote &a, const Quote &b) {
			return b.ask < a.ask;
		});
		done(std::move(list));
	});
	if (pay == get || offer.isZero()) {
		add(std::nullopt);
		add(std::nullopt);
		add(std::nullopt);
		return;
	}
	const auto dex = [=] {
		quoteSton(pay, get, offer, slippageBps, add);
		if (IsGram(pay) || IsGram(get)) {
			quoteDeDust(pay, get, offer, add);
		} else {
			add(std::nullopt);
		}
		quoteTeledex(pay, get, offer, slippageBps, add);
	};
	const auto jetton = IsGram(pay)
		? get
		: IsGram(get)
		? pay
		: QString();
	if (jetton.isEmpty()) {
		dex();
		return;
	}
	// A token still on its launchpad curve trades only there.
	Tokens::RequestToken(_session, jetton, crl::guard(this, [=](
			Tokens::TokenMeta,
			Tokens::TokenMarket market) {
		if (generation != _generation) {
			return;
		} else if (!market.bonding) {
			dex();
			return;
		}
		quoteCurve(pay, get, offer, market.pad, crl::guard(this, [=](
				std::optional<Quote> quote) {
			if (generation != _generation) {
				return;
			} else if (!quote) {
				// Graduated meanwhile or an unknown curve: try the DEX.
				dex();
				return;
			}
			add(std::move(quote));
			add(std::nullopt);
			add(std::nullopt);
		}));
	}), crl::guard(this, [=] {
		if (generation == _generation) {
			dex();
		}
	}));
}

void Router::quoteCurve(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		const QString &pad,
		Fn<void(std::optional<Quote>)> done) {
	const auto buy = IsGram(pay);
	const auto master = buy ? get : pay;
	const auto id = pad.trimmed().toLower();
	const auto in = ToDouble(offer);
	if (!(in > 0.)) {
		done(std::nullopt);
		return;
	}
	const auto finish = [=](Venue venue, double out, double spot) {
		if (!(out >= 1.) || !(spot > 0.)) {
			done(std::nullopt);
			return;
		}
		done(Quote{
			.venue = venue,
			.offer = offer,
			.ask = FromDouble(out),
			.priceImpact = std::clamp(1. - out / spot, 0., 1.),
			.curve = master,
		});
	};
	if (id == u"topblast"_q || id == u"uranus"_q) {
		// get_meme_data: [1] migrated, [6] graduated, [7] alpha, [8] beta,
		// [10] trade fee bps, [11] raised funds, [12] current supply.
		// Virtual reserves: ton = beta + raised, jetton = alpha - supply.
		runGet(master, u"get_meme_data"_q, QJsonArray(), [=](Stack stack) {
			const auto alpha = StackDouble(stack, 7);
			const auto beta = StackDouble(stack, 8);
			const auto feeBps = StackDouble(stack, 10);
			const auto raised = StackDouble(stack, 11);
			const auto supply = StackDouble(stack, 12);
			if (StackTruthy(stack, 1)
				|| StackTruthy(stack, 6)
				|| !alpha || !beta || !feeBps || !raised || !supply) {
				done(std::nullopt);
				return;
			}
			const auto ton = *beta + *raised;
			const auto jetton = *alpha - *supply;
			const auto keep = 1. - std::clamp(*feeBps, 0., 10000.) / 10000.;
			if (!(ton > 0.) || !(jetton > 0.)) {
				done(std::nullopt);
				return;
			}
			if (buy) {
				const auto net = in * keep;
				finish(
					Venue::TopBlast,
					jetton * net / (ton + net),
					net * jetton / ton);
			} else {
				const auto gross = ton * in / (jetton + in);
				finish(
					Venue::TopBlast,
					gross * keep,
					in * ton / jetton * keep);
			}
		}, [=] { done(std::nullopt); });
	} else if (id == u"stonks"_q) {
		// get_bonding_data: [0] progress bps, [1] migration target,
		// [2] x (virtual GRAM), [3] y (virtual jetton), [4] tons collected,
		// [5] max buy percent, [6] tokens sold, [7] presale open.
		// Fee 0.4% of the GRAM side.
		runGet(master, u"get_bonding_data"_q, QJsonArray(), [=](
				Stack stack) {
			const auto target = StackDouble(stack, 1);
			const auto x = StackDouble(stack, 2);
			const auto y = StackDouble(stack, 3);
			const auto collected = StackDouble(stack, 4);
			if (!target || !x || !y || !collected
				|| !(*x > 0.) || !(*y > 0.)) {
				done(std::nullopt);
				return;
			}
			constexpr auto kKeep = 1. - 0.004;
			if (buy) {
				const auto left = *target - *collected;
				if (!(left > 0.)) {
					done(std::nullopt);
					return;
				}
				const auto accepted = std::min(in * kKeep, left);
				finish(
					Venue::Stonks,
					*y - std::ceil(*x * *y / (*x + accepted)),
					accepted * *y / *x);
			} else {
				const auto newX = std::ceil(*x * *y / (*y + in));
				const auto gross = std::min(*x - newX, *collected);
				finish(
					Venue::Stonks,
					gross * kKeep,
					in * *x / *y * kKeep);
			}
		}, [=] { done(std::nullopt); });
	} else {
		done(std::nullopt);
	}
}

void Router::quoteSton(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::optional<Quote>)> done) {
	auto query = QUrlQuery();
	query.addQueryItem(
		u"offer_address"_q,
		IsGram(pay) ? QString::fromLatin1(kStonNative) : pay);
	query.addQueryItem(
		u"ask_address"_q,
		IsGram(get) ? QString::fromLatin1(kStonNative) : get);
	query.addQueryItem(
		u"units"_q,
		QString::fromStdString(offer.toDecimal()));
	query.addQueryItem(
		u"slippage_tolerance"_q,
		QString::number(slippageBps / 10000., 'f', 4));
	query.addQueryItem(u"dex_v2"_q, u"true"_q);
	auto url = QUrl(QString::fromLatin1(kStonApi));
	url.setQuery(query);
	auto request = QNetworkRequest(url);
	request.setTransferTimeout(6000);
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	const auto reply = _network->post(request, QByteArray());
	const auto weak = base::make_weak(this);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (!weak) {
			return;
		}
		const auto object = QJsonDocument::fromJson(
			reply->readAll()).object();
		const auto router = object.value(u"router"_q).toObject();
		const auto major = router.value(u"major_version"_q).toInt();
		const auto minor = router.value(u"minor_version"_q).toInt();
		const auto type = router.value(u"router_type"_q).toString();
		const auto address = router.value(u"address"_q).toString();
		const auto pton = router.value(u"pton_version"_q).toString();
		const auto v1 = (major == 1 && minor == 0)
			&& (Parse(address) == Parse(QString::fromLatin1(kStonV1Router)));
		const auto v2 = (major == 2 && (minor == 1 || minor == 2))
			&& (pton == u"2.1"_q);
		const auto ask = BigUint::FromDecimal(
			object.value(u"ask_units"_q).toString().toStdString());
		const auto ptonWallet = router.value(
			u"pton_wallet_address"_q).toString();
		const auto askWallet = object.value(
			u"ask_jetton_wallet"_q).toString();
		if (reply->error() != QNetworkReply::NoError
			|| type != u"ConstantProduct"_q
			|| (!v1 && !v2)
			|| !ask
			|| !Parse(address)
			|| !Parse(ptonWallet)
			|| !Parse(askWallet)) {
			done(std::nullopt);
			return;
		}
		done(Quote{
			.venue = v1 ? Venue::StonV1 : Venue::StonV2,
			.offer = offer,
			.ask = *ask,
			.priceImpact = object.value(
				u"price_impact"_q).toString().toDouble(),
			.router = address,
			.ptonWallet = ptonWallet,
			.askRouterWallet = askWallet,
		});
	});
}

void Router::quoteDeDust(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		Fn<void(std::optional<Quote>)> done) {
	const auto jetton = IsGram(pay) ? get : pay;
	const auto assetIn = DeDustAsset(pay);
	const auto jettonAsset = DeDustAsset(jetton);
	if (!assetIn || !jettonAsset) {
		done(std::nullopt);
		return;
	}
	const auto estimate = [=](const QString &pool) {
		runGet(pool, u"estimate_swap_out"_q, QJsonArray{
			SliceArg(assetIn),
			NumArg(offer),
		}, [=](Stack stack) {
			const auto out = StackNum(stack, 1);
			if (!out || out->isZero()) {
				done(std::nullopt);
				return;
			}
			done(Quote{
				.venue = Venue::DeDust,
				.offer = offer,
				.ask = *out,
				.pool = pool,
			});
		}, [=] { done(std::nullopt); });
	};
	if (const auto i = _dedustPools.find(jetton); i != end(_dedustPools)) {
		estimate(i->second);
		return;
	}
	runGet(QString::fromLatin1(kDeDustFactory), u"get_pool_address"_q,
		QJsonArray{
			NumArg(BigUint(uint64_t(kDeDustVolatile))),
			SliceArg(DeDustNativeAsset()),
			SliceArg(jettonAsset),
		}, crl::guard(this, [=](Stack stack) {
			const auto pool = StackAddress(stack, 0);
			if (!pool) {
				done(std::nullopt);
				return;
			}
			const auto formatted = Format(*pool);
			_dedustPools[jetton] = formatted;
			estimate(formatted);
		}), [=] { done(std::nullopt); });
}

void Router::runGetTeledex(
		const QString &address,
		const QString &method,
		QJsonArray stack,
		Fn<void(Stack)> done,
		Fn<void()> fail) {
	if (qEnvironmentVariable("GRAM_TELEDEX_TESTNET") != u"1"_q) {
		runGet(
			address,
			method,
			std::move(stack),
			std::move(done),
			std::move(fail));
		return;
	}
	auto request = QNetworkRequest(
		QUrl(QString::fromLatin1(kTeledexTestnetGetMethod)));
	request.setTransferTimeout(6000);
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	const auto body = QJsonDocument(QJsonObject{
		{ u"address"_q, address },
		{ u"method"_q, method },
		{ u"stack"_q, stack },
	}).toJson(QJsonDocument::Compact);
	const auto reply = _network->post(request, body);
	const auto weak = base::make_weak(this);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (!weak) {
			return;
		}
		const auto object = QJsonDocument::fromJson(
			reply->readAll()).object();
		if (reply->error() != QNetworkReply::NoError
			|| !object.contains(u"exit_code"_q)
			|| object.value(u"exit_code"_q).toInt(-1) != 0) {
			if (fail) {
				fail();
			}
			return;
		}
		done(object.value(u"stack"_q).toArray());
	});
}

void Router::teledexVault(
		const QString &factory,
		const QString &master,
		Fn<void(std::optional<QString>)> done) {
	if (const auto i = _teledexVaults.find(master)
		; i != end(_teledexVaults)) {
		done(i->second);
		return;
	}
	const auto remember = crl::guard(this, [=](QString vault) {
		_teledexVaults[master] = vault;
		done(vault);
	});
	const auto fail = [=] { done(std::nullopt); };
	if (IsGram(master)) {
		runGetTeledex(factory, u"tonVaultAddress"_q, QJsonArray(), [=](
				Stack stack) {
			const auto vault = StackAddress(stack, 0);
			if (!vault) {
				fail();
				return;
			}
			remember(Format(*vault));
		}, fail);
		return;
	}
	const auto parsed = Parse(master);
	if (!parsed) {
		fail();
		return;
	}
	runGetTeledex(factory, u"jettonVaultAddress"_q, QJsonArray{
		SliceArg(AddressCell(*parsed)),
	}, crl::guard(this, [=](Stack stack) {
		const auto vault = StackAddress(stack, 0);
		if (!vault) {
			fail();
			return;
		}
		const auto formatted = Format(*vault);
		// A vault learns its jetton wallet through TEP-89 discovery; until
		// then it is not deployed or refunds, so it is not a route yet.
		runGetTeledex(formatted, u"isInitialized"_q, QJsonArray(), [=](
				Stack stack) {
			if (!StackTruthy(stack, 0)) {
				fail();
				return;
			}
			remember(formatted);
		}, fail);
	}), fail);
}

void Router::teledexPool(
		const QString &factory,
		const QString &vaultA,
		const QString &vaultB,
		Fn<void(std::optional<QString>)> done) {
	const auto key = (vaultA < vaultB)
		? (vaultA + QChar('|') + vaultB)
		: (vaultB + QChar('|') + vaultA);
	if (const auto i = _teledexPools.find(key); i != end(_teledexPools)) {
		done(i->second);
		return;
	}
	const auto a = Parse(vaultA);
	const auto b = Parse(vaultB);
	if (!a || !b) {
		done(std::nullopt);
		return;
	}
	runGetTeledex(factory, u"poolAddress"_q, QJsonArray{
		SliceArg(AddressCell(*a)),
		SliceArg(AddressCell(*b)),
	}, crl::guard(this, [=](Stack stack) {
		const auto pool = StackAddress(stack, 0);
		if (!pool) {
			done(std::nullopt);
			return;
		}
		const auto formatted = Format(*pool);
		_teledexPools[key] = formatted;
		done(formatted);
	}), [=] { done(std::nullopt); });
}

void Router::teledexLeg(
		const QString &pool,
		const QString &inVault,
		const BigUint &amount,
		Fn<void(std::optional<TeledexLeg>)> done) {
	const auto vault = Parse(inVault);
	if (!vault || amount.isZero()) {
		done(std::nullopt);
		return;
	}
	// A pool that is not deployed or has no liquidity fails the get-method.
	runGetTeledex(pool, u"expectedOut"_q, QJsonArray{
		SliceArg(AddressCell(*vault)),
		NumArg(amount),
	}, crl::guard(this, [=](Stack stack) {
		const auto out = StackNum(stack, 0);
		if (!out || out->isZero()) {
			done(std::nullopt);
			return;
		}
		const auto value = *out;
		// poolData: [0] lowerVault [1] higherVault [2] lowerReserve
		// [3] higherReserve ...
		runGetTeledex(pool, u"poolData"_q, QJsonArray(), [=](Stack data) {
			const auto lower = StackAddress(data, 0);
			const auto lowerReserve = StackDouble(data, 2);
			const auto higherReserve = StackDouble(data, 3);
			auto impact = 0.;
			if (lower && lowerReserve && higherReserve
				&& *lowerReserve > 0. && *higherReserve > 0.) {
				const auto fromLower = (Format(*lower) == Format(*vault));
				const auto inReserve = fromLower
					? *lowerReserve
					: *higherReserve;
				const auto outReserve = fromLower
					? *higherReserve
					: *lowerReserve;
				const auto spot = ToDouble(amount) * outReserve / inReserve
					* kTeledexFeeKeep;
				if (spot > 0.) {
					impact = std::clamp(1. - ToDouble(value) / spot, 0., 1.);
				}
			}
			done(TeledexLeg{ .out = value, .impact = impact });
		}, [=] { done(TeledexLeg{ .out = value }); });
	}), [=] { done(std::nullopt); });
}

void Router::quoteTeledex(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int /*slippageBps*/,
		Fn<void(std::optional<Quote>)> done) {
	const auto factory = TeledexFactory();
	if (factory.isEmpty()) {
		done(std::nullopt);
		return;
	}
	const auto gram = QString::fromLatin1(Tokens::kGramMaster);
	const auto bothJettons = !IsGram(pay) && !IsGram(get);
	struct State {
		std::optional<Quote> best;
		int waiting = 0;
	};
	const auto state = std::make_shared<State>();
	state->waiting = bothJettons ? 2 : 1;
	const auto offerQuote = [=](std::optional<Quote> quote) {
		if (quote && (!state->best || state->best->ask < quote->ask)) {
			state->best = std::move(quote);
		}
		if (--state->waiting == 0) {
			done(std::move(state->best));
		}
	};
	teledexVault(factory, pay, [=](std::optional<QString> inVault) {
		if (!inVault) {
			offerQuote(std::nullopt);
			if (bothJettons) {
				offerQuote(std::nullopt);
			}
			return;
		}
		// Direct pool.
		teledexVault(factory, get, [=](std::optional<QString> outVault) {
			if (!outVault) {
				offerQuote(std::nullopt);
				return;
			}
			teledexPool(factory, *inVault, *outVault, [=](
					std::optional<QString> pool) {
				if (!pool) {
					offerQuote(std::nullopt);
					return;
				}
				teledexLeg(*pool, *inVault, offer, [=](
						std::optional<TeledexLeg> leg) {
					if (!leg) {
						offerQuote(std::nullopt);
						return;
					}
					offerQuote(Quote{
						.venue = Venue::Teledex,
						.offer = offer,
						.ask = leg->out,
						.priceImpact = leg->impact,
						.teledexInVault = *inVault,
						.teledexPool = *pool,
					});
				});
			});
		});
		if (!bothJettons) {
			return;
		}
		// Jetton -> GRAM -> jetton as one multihop swap message.
		teledexVault(factory, gram, [=](std::optional<QString> tonVault) {
			teledexVault(factory, get, [=](std::optional<QString> outVault) {
				if (!tonVault || !outVault) {
					offerQuote(std::nullopt);
					return;
				}
				teledexPool(factory, *inVault, *tonVault, [=](
						std::optional<QString> first) {
					teledexPool(factory, *tonVault, *outVault, [=](
							std::optional<QString> second) {
						if (!first || !second) {
							offerQuote(std::nullopt);
							return;
						}
						teledexLeg(*first, *inVault, offer, [=](
								std::optional<TeledexLeg> one) {
							if (!one) {
								offerQuote(std::nullopt);
								return;
							}
							const auto mid = one->out;
							const auto firstImpact = one->impact;
							teledexLeg(*second, *tonVault, mid, [=](
									std::optional<TeledexLeg> two) {
								if (!two) {
									offerQuote(std::nullopt);
									return;
								}
								const auto impact = 1.
									- (1. - firstImpact) * (1. - two->impact);
								offerQuote(Quote{
									.venue = Venue::Teledex,
									.offer = offer,
									.ask = two->out,
									.priceImpact = std::clamp(impact, 0., 1.),
									.teledexInVault = *inVault,
									.teledexPool = *first,
									.teledexPool2 = *second,
									.teledexMid = mid,
								});
							});
						});
					});
				});
			});
		});
	});
}

void Router::userJettonWallet(
		const QString &master,
		Fn<void(QString)> done,
		Fn<void()> fail) {
	const auto owner = _session->wallet().addressFriendly(true);
	const auto key = owner + ':' + master;
	if (const auto i = _userWallets.find(key); i != end(_userWallets)) {
		done(i->second);
		return;
	}
	const auto user = Parse(_session->wallet().addressFriendly(true));
	if (!user) {
		fail();
		return;
	}
	runGet(master, u"get_wallet_address"_q, QJsonArray{
		SliceArg(AddressCell(*user)),
	}, crl::guard(this, [=](Stack stack) {
		const auto wallet = StackAddress(stack, 0);
		if (!wallet) {
			fail();
			return;
		}
		const auto formatted = Format(*wallet);
		_userWallets[key] = formatted;
		done(formatted);
	}), fail);
}

void Router::build(
		const QString &pay,
		const QString &get,
		const Quote &quote,
		int slippageBps,
		Fn<void(BuiltSwap)> done,
		Fn<void(QString)> fail) {
	const auto user = Parse(_session->wallet().addressFriendly(true));
	if (!user) {
		fail(u"address"_q);
		return;
	}
	const auto minAsk = ApplySlippage(quote.ask, slippageBps);
	const auto deadline = uint32_t(base::unixtime::now() + kDeadlineSeconds);
	const auto finish = [=](Message message) {
		auto attached = IsGram(pay)
			? message.value.sub(quote.offer)
			: message.value;
		done(BuiltSwap{
			.messages = { std::move(message) },
			.minAsk = minAsk,
			.attachedNano = std::move(attached),
		});
	};
	const auto broken = [=] { fail(u"route"_q); };
	switch (quote.venue) {
	case Venue::StonV1:
	case Venue::StonV2: {
		const auto router = Parse(quote.router);
		const auto pton = Parse(quote.ptonWallet);
		const auto askWallet = Parse(quote.askRouterWallet);
		if (!router || !pton || !askWallet) {
			broken();
			return;
		}
		const auto v1 = (quote.venue == Venue::StonV1);
		if (IsGram(pay)) {
			const auto args = StonTonToJetton{
				.routerPtonWallet = *pton,
				.router = *router,
				.askJettonWallet = *askWallet,
				.offer = quote.offer,
				.minAsk = minAsk,
				.user = *user,
				.deadline = deadline,
			};
			finish(v1 ? StonV1TonToJetton(args) : StonV2TonToJetton(args));
			return;
		}
		userJettonWallet(pay, [=](QString wallet) {
			const auto parsed = Parse(wallet);
			if (!parsed) {
				broken();
				return;
			}
			const auto args = StonJettonToAny{
				.userJettonWallet = *parsed,
				.router = *router,
				.askJettonWallet = *askWallet,
				.offer = quote.offer,
				.minAsk = minAsk,
				.user = *user,
				.askNative = IsGram(get),
				.deadline = deadline,
			};
			finish(v1 ? StonV1JettonToAny(args) : StonV2JettonToAny(args));
		}, broken);
	} return;
	case Venue::TopBlast:
	case Venue::Stonks: {
		const auto master = Parse(quote.curve);
		if (!master) {
			broken();
			return;
		}
		const auto topblast = (quote.venue == Venue::TopBlast);
		if (IsGram(pay)) {
			finish(topblast
				? TopBlastBuyMessage({
					.master = *master,
					.amount = quote.offer,
					.minOut = minAsk,
					.excessesTo = *user,
				})
				: StonksBuyMessage({
					.master = *master,
					.amount = quote.offer,
					.minOut = minAsk,
				}));
			return;
		}
		userJettonWallet(pay, [=](QString wallet) {
			const auto parsed = Parse(wallet);
			if (!parsed) {
				broken();
				return;
			}
			finish(topblast
				? TopBlastSellMessage({
					.userJettonWallet = *parsed,
					.amount = quote.offer,
					.minOut = minAsk,
					.excessesTo = *user,
				})
				: StonksSellMessage({
					.userJettonWallet = *parsed,
					.amount = quote.offer,
					.recipient = *user,
					.minOut = minAsk,
				}));
		}, broken);
	} return;
	case Venue::Teledex: {
		const auto vault = Parse(quote.teledexInVault);
		const auto pool = Parse(quote.teledexPool);
		const auto multihop = !quote.teledexPool2.isEmpty();
		const auto pool2 = multihop
			? Parse(quote.teledexPool2)
			: std::optional<Address>();
		if (!vault || !pool || (multihop && !pool2)) {
			broken();
			return;
		}
		auto args = Wallet::Teledex::SwapArgs{
			.pool = *pool,
			.minAmountOut = minAsk,
			.timeout = uint32_t(
				base::unixtime::now() + kTeledexDeadlineSeconds),
		};
		if (multihop) {
			// Slippage guards both legs; a failed second leg pays out GRAM.
			args.minAmountOut = ApplySlippage(quote.teledexMid, slippageBps);
			args.next.push_back(Wallet::Teledex::Step{
				.pool = *pool2,
				.minAmountOut = minAsk,
			});
		}
		const auto convert = [](Wallet::Teledex::OutMessage message) {
			return Message{
				.to = message.to,
				.value = std::move(message.value),
				.body = std::move(message.body),
			};
		};
		const auto send = [=] {
			if (IsGram(pay)) {
				finish(convert(
					Wallet::Teledex::TonSwap(*vault, quote.offer, args)));
				return;
			}
			userJettonWallet(pay, [=](QString wallet) {
				const auto parsed = Parse(wallet);
				if (!parsed) {
					broken();
					return;
				}
				finish(convert(Wallet::Teledex::JettonSwap(
					*parsed,
					*vault,
					*user,
					quote.offer,
					args)));
			}, broken);
		};
		// A swap into a pool that is not deployed is lost in the vault, so
		// every pool of the route must answer poolData (active, with code)
		// right before the message is built.
		const auto pools = multihop
			? std::vector<QString>{ quote.teledexPool, quote.teledexPool2 }
			: std::vector<QString>{ quote.teledexPool };
		const auto left = std::make_shared<int>(int(pools.size()));
		const auto failed = std::make_shared<bool>(false);
		for (const auto &address : pools) {
			runGetTeledex(address, u"poolData"_q, QJsonArray(), [=](
					Stack stack) {
				const auto lowerReserve = StackNum(stack, 2);
				const auto higherReserve = StackNum(stack, 3);
				if (!lowerReserve
					|| !higherReserve
					|| lowerReserve->isZero()
					|| higherReserve->isZero()) {
					if (!std::exchange(*failed, true)) {
						broken();
					}
					return;
				}
				if (!--*left && !*failed) {
					send();
				}
			}, [=] {
				if (!std::exchange(*failed, true)) {
					broken();
				}
			});
		}
	} return;
	case Venue::DeDust: {
		const auto pool = Parse(quote.pool);
		if (!pool) {
			broken();
			return;
		}
		if (IsGram(pay)) {
			finish(DeDustNativeSwap({
				.nativeVault = *Parse(QString::fromLatin1(kDeDustNativeVault)),
				.pool = *pool,
				.amount = quote.offer,
				.limit = minAsk,
				.deadline = deadline,
			}));
			return;
		}
		const auto asset = DeDustAsset(pay);
		if (!asset) {
			broken();
			return;
		}
		userJettonWallet(pay, [=](QString wallet) {
			runGet(
				QString::fromLatin1(kDeDustFactory),
				u"get_vault_address"_q,
				QJsonArray{ SliceArg(asset) },
				[=](Stack stack) {
					const auto vault = StackAddress(stack, 0);
					const auto parsed = Parse(wallet);
					if (!vault || !parsed) {
						broken();
						return;
					}
					finish(DeDustJettonSwap({
						.userJettonWallet = *parsed,
						.jettonVault = *vault,
						.pool = *pool,
						.amount = quote.offer,
						.limit = minAsk,
						.user = *user,
						.deadline = deadline,
					}));
				},
				broken);
		}, broken);
	} return;
	}
	broken();
}

} // namespace Wallet::Swap
