/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_jettons.h"

#include "base/flat_map.h"
#include "dialogs/ui/dialogs_pill.h"
#include "lang/lang_keys.h"
#include "main/session/session_show.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/discrete_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include <algorithm>
#include "wallet/wallet_market.h"
#include "wallet/wallet_session.h"
#include "styles/style_layers.h"
#include "styles/style_wallet.h"

#include <QtGui/QClipboard>
#include <QtGui/QPainterPath>
#include <QtGui/QGuiApplication>


namespace Wallet {
namespace {

using namespace Tokens;

constexpr auto kChartHeight = 132;

base::flat_map<not_null<Main::Session*>, std::unique_ptr<rpl::variable<bool>>>
	TabStates;

[[nodiscard]] rpl::variable<bool> &TabState(
		not_null<Main::Session*> session) {
	const auto i = TabStates.find(session);
	if (i != end(TabStates)) {
		return *i->second;
	}
	auto &result = TabStates.emplace(
		session,
		std::make_unique<rpl::variable<bool>>(false)).first->second;
	session->lifetime().add([=] {
		TabStates.remove(session);
	});
	return *result;
}

[[nodiscard]] double BalanceAmount(const TokenBalance &balance) {
	return UnitsToAmount(balance.balanceUnits, balance.meta.decimals);
}

[[nodiscard]] QString DisplaySymbol(const TokenMeta &meta) {
	return meta.symbol.isEmpty() ? meta.name : meta.symbol;
}

[[nodiscard]] QString DisplayName(const TokenMeta &meta) {
	return meta.name.isEmpty() ? meta.symbol : meta.name;
}

// Grey price followed by the coloured 24h change, one text line.
class PriceLine final : public Ui::RpWidget {
public:
	explicit PriceLine(QWidget *parent) : RpWidget(parent) {
		resize(width(), st::walletRowDateLabel.style.font->height);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

	void set(const TokenMarket &market) {
		_market = market;
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &font = st::walletRowDateLabel.style.font;
		p.setFont(font);
		if (!_market.valid) {
			p.setPen(st::windowSubTextFg);
			p.drawText(0, font->ascent, u"\u2014"_q);
			return;
		}
		const auto price = FormatPrice(_market.priceUsd) + u"  "_q;
		p.setPen(st::windowSubTextFg);
		p.drawText(0, font->ascent, price);
		if (_market.change24hPct != 0.) {
			p.setPen((_market.change24hPct > 0.)
				? st::boxTextFgGood
				: st::attentionButtonFg);
			p.drawText(
				font->width(price),
				font->ascent,
				FormatChange(_market.change24hPct));
		}
	}

private:
	TokenMarket _market;

};

class Chart final : public Ui::RpWidget {
public:
	explicit Chart(QWidget *parent) : RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

	void set(std::vector<ChartPoint> points, bool loading) {
		_points = std::move(points);
		_loading = loading;
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto r = rect().marginsRemoved({ 0, 4, 0, 4 });
		if (_points.size() < 2) {
			p.setPen(st::windowSubTextFg);
			p.setFont(st::walletRowDateLabel.style.font);
			p.drawText(
				rect(),
				Qt::AlignCenter,
				_loading
					? tr::lng_gram_tokens_loading(tr::now)
					: Localized(
						tr::lng_gram_tokens_no_chart(tr::now),
						"Графика пока нет"));
			return;
		}
		auto min = _points.front().usd;
		auto max = min;
		for (const auto &point : _points) {
			min = std::min(min, point.usd);
			max = std::max(max, point.usd);
		}
		const auto span = (max > min) ? (max - min) : 1.;
		const auto t0 = _points.front().time;
		const auto t1 = std::max(_points.back().time, t0 + 1);
		auto line = QPainterPath();
		for (auto i = 0; i != int(_points.size()); ++i) {
			const auto &point = _points[i];
			const auto x = r.x()
				+ (point.time - t0) * float64(r.width()) / (t1 - t0);
			const auto y = r.y() + r.height()
				- (point.usd - min) * r.height() / span;
			if (!i) {
				line.moveTo(x, y);
			} else {
				line.lineTo(x, y);
			}
		}
		const auto up = (_points.back().usd >= _points.front().usd);
		const auto color = up
			? st::boxTextFgGood->c
			: st::attentionButtonFg->c;
		auto hq = PainterHighQualityEnabler(p);
		auto fill = line;
		fill.lineTo(r.x() + r.width(), r.y() + r.height());
		fill.lineTo(r.x(), r.y() + r.height());
		fill.closeSubpath();
		auto gradient = QLinearGradient(0, r.y(), 0, r.y() + r.height());
		auto top = color;
		top.setAlphaF(0.22);
		auto bottom = color;
		bottom.setAlphaF(0.);
		gradient.setColorAt(0., top);
		gradient.setColorAt(1., bottom);
		p.fillPath(fill, gradient);
		p.setPen(QPen(color, st::lineWidth * 2));
		p.setBrush(Qt::NoBrush);
		p.drawPath(line);
	}

private:
	std::vector<ChartPoint> _points;
	bool _loading = true;

};

// Coloured 24h change, sized to its text so it can sit right-aligned.
class ChangeLine final : public Ui::RpWidget {
public:
	ChangeLine(QWidget *parent, const TokenMarket &market)
	: RpWidget(parent)
	, _text((market.valid && market.change24hPct != 0.)
		? FormatChange(market.change24hPct)
		: QString())
	, _good(market.change24hPct > 0.) {
		const auto &font = st::walletRowDateLabel.style.font;
		resize(font->width(_text), font->height);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		if (_text.isEmpty()) {
			return;
		}
		auto p = QPainter(this);
		const auto &font = st::walletRowDateLabel.style.font;
		p.setFont(font);
		p.setPen(_good ? st::boxTextFgGood : st::attentionButtonFg);
		p.drawText(0, font->ascent, _text);
	}

private:
	QString _text;
	bool _good = false;

};

// Thousands grouped by a space: "1 550".
[[nodiscard]] QString GroupedInt(double value) {
	auto digits = QString::number(int64(std::llround(std::max(value, 0.))));
	for (auto i = int(digits.size()) - 3; i > 0; i -= 3) {
		digits.insert(i, QChar(0x00A0));
	}
	return digits;
}

// Draws the cached round picture exactly in `rect`, clipped to a circle
// so a non-square or square-cornered source never shows its corners.
void PaintRoundImage(QPainter &p, const QRect &rect, const QImage &image) {
	auto hq = PainterHighQualityEnabler(p);
	if (image.isNull()) {
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect);
		return;
	}
	auto path = QPainterPath();
	path.addEllipse(rect);
	p.save();
	p.setClipPath(path);
	p.drawImage(rect, image);
	p.restore();
}

// "TopBlast · Бондинг · 38.9%" + "602 / 1 550 GRAM", then the Telegram
// brand gradient bar. Used under the chart plate on the token screen.
class BondingBlock final : public Ui::RpWidget {
public:
	explicit BondingBlock(QWidget *parent) : RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		resize(width(), 0);
	}

	void setMarket(const TokenMarket &market) {
		_market = market;
		resizeToWidth(width());
		update();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return _market.bonding
			? (st::normalFont->height
				+ style::ConvertScale(6)
				+ style::ConvertScale(6))
			: 0;
	}

	void paintEvent(QPaintEvent *e) override {
		if (!_market.bonding) {
			return;
		}
		auto p = QPainter(this);
		const auto &font = st::normalFont;
		const auto &bold = st::semiboldFont;
		auto label = Localized(u"Bonding"_q, "Бондинг");
		if (!_market.pad.isEmpty()) {
			label = PadDisplayName(_market.pad) + u" · "_q + label;
		}
		label += u" · "_q;
		const auto percent = QString::number(
			std::clamp(_market.bondingProgress, 0., 100.),
			'f',
			1) + u"%"_q;
		p.setFont(font);
		p.setPen(st::windowSubTextFg);
		p.drawText(0, font->ascent, label);
		p.setFont(bold);
		p.setPen(st::windowBoldFg);
		p.drawText(font->width(label), font->ascent, percent);
		if (_market.bondingTarget > 0.) {
			const auto right = GroupedInt(_market.bondingCollected)
				+ u" / "_q
				+ GroupedInt(_market.bondingTarget)
				+ u" GRAM"_q;
			p.setFont(font);
			p.setPen(st::windowSubTextFg);
			p.drawText(width() - font->width(right), font->ascent, right);
		}
		const auto barHeight = style::ConvertScale(6);
		const auto bar = QRect(0, height() - barHeight, width(), barHeight);
		auto hq = PainterHighQualityEnabler(p);
		auto track = st::windowSubTextFg->c;
		track.setAlphaF(0.2);
		p.setPen(Qt::NoPen);
		p.setBrush(track);
		p.drawRoundedRect(bar, barHeight / 2., barHeight / 2.);
		const auto filled = int(std::round(bar.width()
			* std::clamp(_market.bondingProgress, 0., 100.) / 100.));
		if (filled > 0) {
			auto gradient = QLinearGradient(
				bar.x(),
				0,
				bar.x() + bar.width(),
				0);
			gradient.setColorAt(0., QColor(0x2E, 0x7F, 0xEE));
			gradient.setColorAt(1., QColor(0x1A, 0xC3, 0xFC));
			p.setBrush(gradient);
			p.drawRoundedRect(
				QRect(
					bar.x(),
					bar.y(),
					std::max(filled, barHeight),
					barHeight),
				barHeight / 2.,
				barHeight / 2.);
		}
	}

private:
	TokenMarket _market;

};

// Same metrics as a transaction row (walletRow*): round picture, name with
// the verified badge and the amount on the left, value in dollars and the
// 24h change on the right. Painted in one widget, so nothing can stay
// hidden when the list is rebuilt while it is visible.
class TokenRowButton final : public Ui::SettingsButton {
public:
	TokenRowButton(
		QWidget *parent,
		not_null<Main::Session*> session,
		TokenBalance balance)
	: SettingsButton(parent, rpl::single(QString()))
	, _session(session)
	, _balance(std::move(balance))
	, _amount(BalanceAmount(_balance)) {
		const auto side = style::ConvertScale(40);
		_image = LetterAvatar(DisplaySymbol(_balance.meta), side);
		RequestTokenImage(
			session,
			_balance.meta.master,
			side,
			crl::guard(this, [=](QImage image) {
				if (!image.isNull()) {
					_image = std::move(image);
					update();
				}
			}));
		VerifiedListReady(
			session
		) | rpl::on_next([=] {
			update();
		}, lifetime());
	}

protected:
	int resizeGetHeight(int newWidth) override {
		const auto &padding = st::walletRowPadding;
		const auto content = st::walletRowTitleLabel.style.font->height
			+ st::walletRowSkip
			+ st::walletRowDateLabel.style.font->height;
		return std::max(
			padding.top() + content + padding.bottom(),
			style::ConvertScale(56));
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = Painter(this);
		const auto over = (isOver() || isDown()) && !isDisabled();
		paintBg(p, e->rect(), over);
		paintRipple(p, 0, 0);

		const auto &padding = st::walletRowPadding;
		const auto &titleFont = st::walletRowTitleLabel.style.font;
		const auto &subFont = st::walletRowDateLabel.style.font;
		const auto &majorFont = st::walletRowAmountMajorLabel.style.font;
		const auto side = style::ConvertScale(40);
		const auto content = titleFont->height
			+ st::walletRowSkip
			+ subFont->height;
		const auto top = (height() - content) / 2;
		const auto subTop = top + titleFont->height + st::walletRowSkip;

		PaintRoundImage(
			p,
			QRect(st::walletRowIconLeft, (height() - side) / 2, side, side),
			_image);

		// Right column: value and the 24h change.
		const auto major = _balance.market.valid
			? FormatUsd(_amount * _balance.market.priceUsd)
			: QString(QChar(0x2014));
		const auto change = (_balance.market.valid
			&& _balance.market.change24hPct != 0.)
			? FormatChange(_balance.market.change24hPct)
			: QString();
		const auto right = width() - padding.right();
		p.setFont(majorFont);
		p.setPen(st::windowFg);
		p.drawText(
			right - majorFont->width(major),
			top + majorFont->ascent,
			major);
		if (!change.isEmpty()) {
			p.setFont(subFont);
			p.setPen((_balance.market.change24hPct > 0.)
				? st::boxTextFgGood
				: st::attentionButtonFg);
			p.drawText(
				right - subFont->width(change),
				subTop + subFont->ascent,
				change);
		}

		// Left column: name with the badge, then the amount.
		const auto left = st::walletRowIconLeft + side + style::ConvertScale(12);
		const auto verified = IsVerified(_session, _balance.meta.master);
		const auto badge = style::ConvertScale(16);
		const auto badgeSkip = style::ConvertScale(4);
		const auto nameMax = right
			- majorFont->width(major)
			- st::walletRowSkip * 4
			- left
			- (verified ? (badge + badgeSkip) : 0);
		const auto name = titleFont->elided(
			DisplayName(_balance.meta),
			std::max(nameMax, 0));
		p.setFont(titleFont);
		p.setPen(st::windowBoldFg);
		p.drawText(left, top + titleFont->ascent, name);
		if (verified) {
			PaintVerifiedBadge(
				p,
				left + titleFont->width(name) + badgeSkip,
				top + (titleFont->height - badge) / 2,
				badge);
		}
		const auto sub = FormatTokenAmount(_amount)
			+ u' '
			+ DisplaySymbol(_balance.meta);
		const auto subMax = right
			- (change.isEmpty() ? 0 : subFont->width(change))
			- st::walletRowSkip * 4
			- left;
		p.setFont(subFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			left,
			subTop + subFont->ascent,
			subFont->elided(sub, std::max(subMax, 0)));
	}

private:
	const not_null<Main::Session*> _session;
	const TokenBalance _balance;
	const double _amount = 0.;
	QImage _image;

};

void AddTokenRow(
		not_null<Ui::VerticalLayout*> list,
		std::shared_ptr<Main::SessionShow> show,
		TokenBalance balance) {
	const auto button = list->add(object_ptr<TokenRowButton>(
		list,
		&show->session(),
		balance));
	button->setClickedCallback([=] {
		ShowTokenBox(show, balance);
	});
	button->show();
}

[[nodiscard]] TokenBalance NativeBalance(not_null<Main::Session*> session) {
	auto result = TokenBalance{
		.meta = TokenMeta{
			.master = QString::fromLatin1(kGramMaster),
			.symbol = u"GRAM"_q,
			.name = u"Gram"_q,
			.decimals = 9,
		},
		.balanceUnits = QString::number(session->wallet().balanceNano()),
	};
	RequestToken(session, result.meta.master, [&](
			TokenMeta,
			TokenMarket market) {
		result.market = market; // synchronous for the native coin
	});
	return result;
}

} // namespace

bool TokensTab(not_null<Main::Session*> session) {
	return TabState(session).current();
}

rpl::producer<bool> TokensTabValue(not_null<Main::Session*> session) {
	return TabState(session).value();
}

void SetTokensTab(not_null<Main::Session*> session, bool tokens) {
	TabState(session) = tokens;
}

not_null<Ui::RpWidget*> AddTokensList(
		not_null<Ui::VerticalLayout*> column,
		std::shared_ptr<Main::SessionShow> show) {
	const auto session = &show->session();
	const auto wrap = column->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			column,
			object_ptr<Ui::VerticalLayout>(column)));
	const auto content = wrap->entity();
	const auto list = content->add(object_ptr<Ui::VerticalLayout>(content));
	const auto status = content->add(
		object_ptr<Ui::FlatLabel>(
			content,
			QString(),
			st::walletRowDateLabel),
		st::boxRowPadding + style::margins(
			0,
			st::walletRowsTopSkip,
			0,
			st::walletRowsTopSkip),
		style::al_top);
	struct State {
		std::vector<TokenBalance> jettons;
		bool loading = false;
		bool loaded = false;
		int generation = 0;
	};
	const auto state = content->lifetime().make_state<State>();

	const auto rebuild = [=] {
		list->clear();
		auto rows = std::vector<TokenBalance>();
		rows.push_back(NativeBalance(session));
		auto jettons = state->jettons;
		const auto value = [](const TokenBalance &balance) {
			return balance.market.valid
				? BalanceAmount(balance) * balance.market.priceUsd
				: 0.;
		};
		ranges::stable_sort(jettons, ranges::greater(), value);
		const auto usdt = ranges::find_if(jettons, [](const TokenBalance &entry) {
			return entry.meta.master == QString::fromLatin1(kUsdtMaster);
		});
		if (usdt != end(jettons)) {
			std::rotate(begin(jettons), usdt, usdt + 1);
		}
		rows.insert(end(rows), begin(jettons), end(jettons));
		for (const auto &balance : rows) {
			AddTokenRow(list, show, balance);
		}
		Ui::AddSkip(list, st::walletRowsTopSkip);
		const auto text = (state->loading && !state->loaded)
			? Localized(
				tr::lng_gram_tokens_loading(tr::now),
				"Загрузка токенов…")
			: state->jettons.empty()
			? Localized(
				tr::lng_gram_tokens_empty(tr::now),
				"В этом кошельке пока нет токенов.")
			: QString();
		status->setText(text);
		status->setVisible(!text.isEmpty());
		if (const auto width = content->width()) {
			content->resizeToWidth(width);
		}
	};
	const auto weak = base::make_weak(wrap);
	const auto reload = [=] {
		const auto generation = ++state->generation;
		state->loading = true;
		rebuild();
		RequestBalances(session, [=](std::vector<TokenBalance> list) {
			if (!weak.get() || state->generation != generation) {
				return;
			}
			state->jettons = std::move(list);
			state->loading = false;
			state->loaded = true;
			rebuild();
		});
	};

	TokensTabValue(
		session
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		reload();
	}, wrap->lifetime());
	session->wallet().balanceNanoValue(
	) | rpl::skip(1) | rpl::filter([=] {
		return TokensTab(session);
	}) | rpl::on_next([=] {
		rebuild();
	}, wrap->lifetime());

	wrap->toggleOn(TokensTabValue(session));
	wrap->finishAnimating();
	return wrap;
}

namespace {

// Rounded dark plate as the wallet draws its islands; children sit inside
// the shadow extend, which the caller adds to their margins.
class TokenPlate final : public Ui::VerticalLayout {
public:
	explicit TokenPlate(QWidget *parent)
	: VerticalLayout(parent)
	, _shadow(st::walletInfoIslandShadow)
	, _extend(_shadow.extend()) {
		paintOn([=](QPainter &p) {
			const auto plate = rect().marginsRemoved(_extend);
			Dialogs::PaintPillBackground(
				p,
				_shadow,
				plate,
				st::walletSwapCardRadius);
			for (const auto row : _separated) {
				if (row->isHidden() || !row->height()) {
					continue;
				}
				p.fillRect(
					plate.x() + st::walletSwapRowTextLeft,
					row->y(),
					plate.width() - st::walletSwapRowTextLeft,
					st::lineWidth,
					st::shadowFg);
			}
		});
	}

	[[nodiscard]] QMargins extend() const {
		return _extend;
	}
	void separateAbove(not_null<QWidget*> row) {
		_separated.push_back(row);
	}

private:
	Ui::BoxShadow _shadow;
	QMargins _extend;
	std::vector<not_null<QWidget*>> _separated;

};

// "420" large and "UTYA" a step smaller on one baseline, centred.
class BalanceLine final : public Ui::RpWidget {
public:
	BalanceLine(QWidget *parent, QString amount, QString symbol)
	: RpWidget(parent)
	, _amount(std::move(amount))
	, _symbol(std::move(symbol)) {
		resize(width(), st::walletTokenAmountFont->height);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &big = st::walletTokenAmountFont;
		const auto &small = st::walletTokenSymbolFont;
		const auto gap = big->spacew;
		const auto full = big->width(_amount) + gap + small->width(_symbol);
		const auto left = (width() - full) / 2;
		p.setPen(st::windowBoldFg);
		p.setFont(big);
		p.drawText(left, big->ascent, _amount);
		p.setFont(small);
		p.drawText(left + big->width(_amount) + gap, big->ascent, _symbol);
	}

private:
	QString _amount;
	QString _symbol;

};

// Price on the left, the change for the shown range on the right.
class PriceHeader final : public Ui::RpWidget {
public:
	explicit PriceHeader(QWidget *parent) : RpWidget(parent) {
		resize(width(), st::semiboldFont->height + st::normalFont->height);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

	void set(double priceUsd, std::optional<double> change, QString range) {
		_price = (priceUsd > 0.) ? FormatPrice(priceUsd) : u"\u2014"_q;
		_change = change;
		_range = std::move(range);
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &font = st::walletSwapSymbolFont;
		const auto baseline = (height() - font->height) / 2 + font->ascent;
		p.setFont(font);
		p.setPen(st::windowBoldFg);
		p.drawText(0, baseline, _price);
		if (!_change) {
			return;
		}
		const auto range = u" "_q + _range;
		const auto change = FormatChange(*_change);
		const auto &normal = st::normalFont;
		const auto normalBaseline = (height() - normal->height) / 2
			+ normal->ascent;
		p.setFont(normal);
		p.setPen(st::windowSubTextFg);
		const auto rangeLeft = width() - normal->width(range);
		p.drawText(rangeLeft, normalBaseline, range);
		p.setPen((*_change >= 0.) ? st::boxTextFgGood : st::boxTextFgError);
		p.drawText(rangeLeft - normal->width(change), normalBaseline, change);
	}

private:
	QString _price;
	std::optional<double> _change;
	QString _range;

};

// 24h / 7d / 30d as plain text, the active one in the accent colour.
class RangeSwitch final : public Ui::RpWidget {
public:
	RangeSwitch(QWidget *parent, std::vector<QString> labels)
	: RpWidget(parent)
	, _labels(std::move(labels)) {
		resize(width(), st::walletTokenRangeHeight);
		setMouseTracking(true);
		setCursor(style::cur_pointer);
	}

	void setActive(int index) {
		_active = index;
		update();
	}
	[[nodiscard]] rpl::producer<int> chosen() const {
		return _chosen.events();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.setFont(st::semiboldFont);
		const auto baseline = (height() - st::semiboldFont->height) / 2
			+ st::semiboldFont->ascent;
		for (auto i = 0; i != int(_labels.size()); ++i) {
			p.setPen((i == _active)
				? st::windowActiveTextFg
				: (i == _over)
				? st::windowSubTextFgOver
				: st::windowSubTextFg);
			p.drawText(left(i), baseline, _labels[i]);
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = indexAt(e->pos().x());
		if (_over != over) {
			_over = over;
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto index = indexAt(e->pos().x());
		if (index >= 0 && index != _active) {
			setActive(index);
			_chosen.fire_copy(index);
		}
	}

private:
	[[nodiscard]] int left(int index) const {
		auto result = 0;
		for (auto i = 0; i != index; ++i) {
			result += st::semiboldFont->width(_labels[i])
				+ style::ConvertScale(18);
		}
		return result;
	}
	[[nodiscard]] int indexAt(int x) const {
		for (auto i = 0; i != int(_labels.size()); ++i) {
			const auto from = left(i) - style::ConvertScale(9);
			const auto till = left(i)
				+ st::semiboldFont->width(_labels[i])
				+ style::ConvertScale(9);
			if (x >= from && x < till) {
				return i;
			}
		}
		return -1;
	}

	std::vector<QString> _labels;
	int _active = 0;
	int _over = -1;
	rpl::event_stream<int> _chosen;

};

// Icon, label and the value on the right; clickable when it copies.
class InfoRow final : public Ui::AbstractButton {
public:
	InfoRow(
		QWidget *parent,
		const style::icon &icon,
		QString label,
		QString value)
	: AbstractButton(parent)
	, _icon(icon)
	, _label(std::move(label))
	, _value(std::move(value)) {
		resize(width(), st::walletSwapRowHeight);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		_icon.paint(
			p,
			st::walletSwapRowIconLeft,
			(height() - _icon.height()) / 2,
			width());
		const auto baseline = (height() - st::normalFont->height) / 2
			+ st::normalFont->ascent;
		const auto right = width() - st::walletSwapRowRight;
		const auto valueWidth = st::normalFont->width(_value);
		p.setFont(st::normalFont);
		p.setPen(isOver() ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(right - valueWidth, baseline, _value);
		p.setPen(st::windowBoldFg);
		p.drawText(st::walletSwapRowTextLeft, baseline, _label);
	}

private:
	const style::icon &_icon;
	QString _label;
	QString _value;

};

[[nodiscard]] QString ShortAddress(const QString &address) {
	return (address.size() > 14)
		? (address.left(6) + u"\u2026"_q + address.right(6))
		: address;
}

} // namespace

void ShowSendPicker(std::shared_ptr<Main::SessionShow> show) {
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		const auto session = &show->session();
		box->setStyle(st::walletSwapBox);
		box->setWidth(st::boxWideWidth);
		box->setTitle(rpl::single(Localized(
			tr::lng_gram_swap_choose(tr::now),
			"Выберите токен")));
		box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
		const auto list = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins());
		const auto add = [=](const TokenBalance &balance) {
			const auto row = list->add(object_ptr<TokenRowButton>(
				list,
				session,
				balance));
			row->setClickedCallback([=] {
				box->closeBox();
				ShowAssetSend(show, balance);
			});
			row->show();
		};
		add(NativeBalance(session));
		const auto status = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				Localized(tr::lng_gram_tokens_loading(tr::now), "Загрузка токенов…"),
				st::walletRowDateLabel),
			st::boxRowPadding);
		RequestBalances(session, crl::guard(box, [=](
				std::vector<TokenBalance> balances) {
			for (const auto &balance : balances) {
				add(balance);
			}
			status->setText(QString());
			status->hide();
			list->resizeToWidth(box->verticalLayout()->width());
		}), false);
	}));
}

void ShowTokenBox(
		std::shared_ptr<Main::SessionShow> show,
		TokenBalance balance) {
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		const auto session = &show->session();
		const auto master = balance.meta.master;
		const auto native = IsNative(master);
		box->setStyle(st::walletSwapBox);
		box->setWidth(st::boxWideWidth);
		box->setNoContentMargin(true);

		const auto container = box->verticalLayout();
		const auto extend = Ui::BoxShadow(st::walletInfoIslandShadow).extend();
		const auto &cardMargin = st::walletSwapCardMargin;
		const auto plateMargin = [&](int top) {
			return style::margins(
				cardMargin.left() - extend.left(),
				top - extend.top(),
				cardMargin.right() - extend.right(),
				0);
		};

		// Header: back, the token name, close.
		const auto header = container->add(
			object_ptr<Ui::FixedHeightWidget>(
				container,
				st::walletTokenHeaderHeight));
		const auto back = Ui::CreateChild<Ui::IconButton>(
			header,
			st::walletTokenBack);
		back->setClickedCallback([=] { box->closeBox(); });
		const auto close = Ui::CreateChild<Ui::IconButton>(
			header,
			st::boxTitleClose);
		close->setClickedCallback([=] { box->closeBox(); });
		const auto title = Ui::CreateChild<Ui::FlatLabel>(
			header,
			DisplayName(balance.meta),
			st::boxTitle);
		title->setAttribute(Qt::WA_TransparentForMouseEvents);
		const auto badgeSize = style::ConvertScale(18);
		const auto badgeSkip = style::ConvertScale(5);
		const auto badge = Ui::CreateChild<Ui::RpWidget>(header);
		badge->resize(badgeSize, badgeSize);
		badge->setAttribute(Qt::WA_TransparentForMouseEvents);
		badge->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(badge);
			PaintVerifiedBadge(p, 0, 0, badgeSize);
		}, badge->lifetime());
		const auto layoutHeader = [=](int width) {
			const auto top = (header->height() - back->height()) / 2;
			back->moveToLeft(0, top, width);
			close->moveToRight(0, top, width);
			const auto verified = IsVerified(session, master);
			const auto available = width
				- back->width()
				- close->width()
				- (verified ? (badgeSize + badgeSkip) : 0);
			title->resizeToWidth(
				std::min(title->textMaxWidth(), std::max(available, 1)));
			title->moveToLeft(
				back->width(),
				(header->height() - title->height()) / 2,
				width);
			badge->moveToLeft(
				back->width() + title->width() + badgeSkip,
				(header->height() - badgeSize) / 2,
				width);
			badge->setVisible(verified);
		};
		header->widthValue(
		) | rpl::on_next(layoutHeader, header->lifetime());
		VerifiedListReady(
			session
		) | rpl::on_next([=] {
			layoutHeader(header->width());
		}, header->lifetime());

		// Logo, balance, its dollar value.
		const auto side = st::walletTokenLogo;
		const auto logo = container->add(
			object_ptr<Ui::FixedHeightWidget>(container, side),
			style::margins(0, st::walletRowSkip, 0, 0));
		logo->setAttribute(Qt::WA_TransparentForMouseEvents);
		const auto image = logo->lifetime().make_state<QImage>();
		logo->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(logo);
			const auto rect = QRect((logo->width() - side) / 2, 0, side, side);
			PaintRoundImage(p, rect, *image);
		}, logo->lifetime());
		const auto weakLogo = base::make_weak(logo);
		RequestTokenImage(
			session,
			master,
			side,
			[=](QImage i) {
				if (const auto strong = weakLogo.get()) {
					*image = std::move(i);
					strong->update();
				}
			});

		const auto amount = BalanceAmount(balance);
		container->add(
			object_ptr<BalanceLine>(
				container,
				FormatTokenAmount(amount),
				DisplaySymbol(balance.meta)),
			style::margins(0, st::walletRowSkip * 3, 0, 0));
		container->add(
			object_ptr<Ui::FlatLabel>(
				container,
				balance.market.valid
					? (u"\u2248 "_q
						+ FormatUsd(amount * balance.market.priceUsd))
					: QString(),
				st::walletRowDateLabel),
			style::margins(0, st::walletRowSkip, 0, 0),
			style::al_top)->setAttribute(Qt::WA_TransparentForMouseEvents);

		// Buy / Sell / Send, as Add Funds / Send in the wallet itself.
		const auto openSwap = [=](bool buy) {
			const auto controller = session->tryResolveWindow();
			if (!controller) {
				return;
			}
			box->closeBox();
			const auto gram = QString::fromLatin1(kGramMaster);
			OpenSwap(controller, buy ? gram : master, buy ? master : gram);
		};
		const auto buttons = container->add(
			object_ptr<Ui::FixedHeightWidget>(
				container,
				st::walletSendButton.height),
			style::margins(
				cardMargin.left(),
				st::walletRowsTopSkip * 2,
				cardMargin.right(),
				0));
		auto pills = std::vector<not_null<Ui::RoundButton*>>();
		const auto addPill = [&](QString text, Fn<void()> callback) {
			const auto button = Ui::CreateChild<Ui::RoundButton>(
				buttons,
				rpl::single(std::move(text)),
				st::walletSendButton);
			button->setTextTransform(
				Ui::RoundButtonTextTransform::NoTransform);
			button->setClickedCallback(std::move(callback));
			pills.push_back(button);
		};
		if (!native) {
			addPill(
				Localized(tr::lng_gram_tokens_buy(tr::now), "Купить"),
				[=] { openSwap(true); });
			addPill(
				Localized(tr::lng_gram_tokens_sell(tr::now), "Продать"),
				[=] { openSwap(false); });
		}
		addPill(
			Localized(tr::lng_gram_tokens_send(tr::now), "Отправить"),
			[=] {
				ShowAssetSend(show, balance);
			});
		buttons->widthValue() | rpl::on_next([=](int width) {
			const auto count = int(pills.size());
			const auto skip = st::walletButtonsSkip;
			const auto single = (width - (count - 1) * skip) / count;
			auto left = 0;
			for (auto i = 0; i != count; ++i) {
				const auto last = (i + 1 == count);
				pills[i]->setFullWidth(last ? (width - left) : single);
				pills[i]->moveToLeft(left, 0, width);
				left += single + skip;
			}
		}, buttons->lifetime());

		// Price, change, chart and the range switch.
		const auto pricePlate = container->add(
			object_ptr<TokenPlate>(container),
			plateMargin(st::walletRowsTopSkip * 2));
		const auto inner = style::margins(
			extend.left() + st::walletSwapCardPadding.left(),
			0,
			extend.right() + st::walletSwapCardPadding.right(),
			0);
		Ui::AddSkip(
			pricePlate,
			extend.top() + st::walletSwapCardPadding.top());
		const auto price = pricePlate->add(
			object_ptr<PriceHeader>(pricePlate),
			inner);
		const auto rangeLabels = std::vector<QString>{
			Localized(tr::lng_gram_tokens_range_day(tr::now), "24ч"),
			Localized(tr::lng_gram_tokens_range_week(tr::now), "7д"),
			Localized(tr::lng_gram_tokens_range_month(tr::now), "30д"),
		};
		const auto rangeName = [=](int index) {
			return (index == 0)
				? Localized(u"24h"_q, "за 24ч")
				: (index == 1)
				? Localized(u"7d"_q, "за 7д")
				: Localized(u"30d"_q, "за 30д");
		};
		price->set(
			balance.market.priceUsd,
			balance.market.valid
				? std::make_optional(balance.market.change24hPct)
				: std::nullopt,
			rangeName(0));
		if (!native) {
			const auto chart = pricePlate->add(
				object_ptr<Chart>(pricePlate),
				inner + style::margins(0, st::walletRowSkip, 0, 0));
			chart->resize(chart->width(), st::walletTokenChartHeight);
			const auto range = pricePlate->add(
				object_ptr<RangeSwitch>(pricePlate, rangeLabels),
				inner + style::margins(0, st::walletRowSkip, 0, 0));
			const auto weakChart = base::make_weak(chart);
			const auto market = balance.market;
			const auto revision = chart->lifetime().make_state<int>(0);
			const auto load = [=](int index) {
				const auto request = ++*revision;
				chart->set({}, true);
				const auto kind = (index == 2)
					? ChartRange::Month
					: (index == 1)
					? ChartRange::Week
					: ChartRange::Day;
				RequestChart(session, master, kind, [=](auto points) {
					const auto strong = weakChart.get();
					if (!strong || request != *revision) {
						return;
					}
					auto change = std::optional<double>();
					if (points.size() > 1 && points.front().usd > 0.) {
						change = (points.back().usd / points.front().usd
							- 1.) * 100.;
					} else if (index == 0 && market.valid) {
						change = market.change24hPct;
					}
					price->set(market.priceUsd, change, rangeName(index));
					static_cast<Chart*>(strong)->set(
						std::move(points),
						false);
				});
			};
			range->chosen() | rpl::on_next(load, range->lifetime());
			load(0);

			const auto bonding = pricePlate->add(
				object_ptr<BondingBlock>(pricePlate),
				inner + style::margins(0, st::walletRowSkip * 2, 0, 0));
			bonding->setMarket(balance.market);
			const auto weakBonding = base::make_weak(bonding);
			RequestToken(session, master, [=](TokenMeta, TokenMarket fresh) {
				if (const auto strong = weakBonding.get()) {
					static_cast<BondingBlock*>(strong)->setMarket(fresh);
				}
			});
		}
		Ui::AddSkip(
			pricePlate,
			st::walletSwapCardPadding.bottom() + extend.bottom());

		// Market cap, holders, address.
		const auto infoPlate = container->add(
			object_ptr<TokenPlate>(container),
			plateMargin(st::walletSwapDetailsSkip));
		const auto rowMargin = style::margins(
			extend.left(),
			0,
			extend.right(),
			0);
		Ui::AddSkip(infoPlate, extend.top());
		auto first = true;
		const auto addInfo = [&](
				const style::icon &icon,
				QString label,
				QString value) {
			const auto row = infoPlate->add(
				object_ptr<InfoRow>(
					infoPlate,
					icon,
					std::move(label),
					std::move(value)),
				rowMargin);
			if (!first) {
				infoPlate->separateAbove(row);
			}
			first = false;
			return row;
		};
		if (balance.market.mcapUsd > 0.) {
			addInfo(
				st::walletTokenIconMcap,
				Localized(tr::lng_gram_tokens_mcap(tr::now), "Капитализация"),
				FormatUsd(balance.market.mcapUsd));
		}
		if (balance.market.holders > 0) {
			addInfo(
				st::walletTokenIconHolders,
				Localized(tr::lng_gram_tokens_holders(tr::now), "Холдеры"),
				QLocale().toString(balance.market.holders));
		}
		const auto address = addInfo(
			st::walletTokenIconAddress,
			Localized(tr::lng_gram_tokens_address(tr::now), "Адрес"),
			native
				? Localized(
					tr::lng_gram_tokens_native(tr::now),
					"Нативная монета")
				: ShortAddress(master));
		if (!native) {
			address->setClickedCallback([=] {
				QGuiApplication::clipboard()->setText(master);
				show->showToast(Localized(
					tr::lng_gram_tokens_copied(tr::now),
					"Адрес скопирован."));
			});
		} else {
			address->setAttribute(Qt::WA_TransparentForMouseEvents);
		}
		Ui::AddSkip(infoPlate, extend.bottom());
		Ui::AddSkip(container, st::walletSwapButtonMargin.bottom());
	}));
}

} // namespace Wallet
