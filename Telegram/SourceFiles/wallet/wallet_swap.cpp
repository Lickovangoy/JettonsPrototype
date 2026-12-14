/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap.h"

#include "base/call_delayed.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "dialogs/ui/dialogs_pill.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/session/session_show.h"
#include "ui/effects/animations.h"
#include "ui/effects/animation_value.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/round_rect.h"
#include "ui/text/text_utilities.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/table_layout.h"
#include "ui/wrap/vertical_layout.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_jettons.h"
#include "wallet/wallet_market.h"
#include "wallet/wallet_palette.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_swap_routes.h"
#include "wallet/wallet_tokens_api.h"
#include "wallet/wallet_ton_connect.h"
#include "wallet/wallet_ton_connect_request.h"
#include "wallet/wallet_ton_connect_request_box.h"
#include "wallet/wallet_unlock.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"
#include "styles/style_wallet.h"

#include "wallet_engine.hpp"

#include <QtCore/QUuid>
#include <QtCore/QRandomGenerator>
#include <QtCore/QRegularExpression>

#include <cmath>

namespace Wallet {
namespace {

namespace engine = wallet_engine;
using Gram::CellKit::BigUint;
using Swap::Quote;

constexpr auto kSwapTurn = crl::time(850);
constexpr auto kSwapFinish = crl::time(1300);
constexpr auto kQuoteDelay = crl::time(160);
constexpr auto kQuoteLifetime = crl::time(30 * 1000);
constexpr auto kDefaultSlippageBps = 100;
constexpr auto kGramDecimals = 9;

[[nodiscard]] QString GramMaster() {
	return QString::fromLatin1(Tokens::kGramMaster);
}

[[nodiscard]] bool IsGram(const QString &master) {
	return master == GramMaster();
}

[[nodiscard]] QString FormatUnits(const BigUint &units, int decimals) {
	const auto full = QString::fromStdString(units.toAmount(decimals, decimals));
	const auto dot = full.indexOf('.');
	if (dot < 0) {
		return full;
	}
	const auto integer = full.left(dot);
	if (integer != u"0"_q) {
		const auto keep = (integer.size() >= 4) ? 2 : 4;
		return QString::fromStdString(units.toAmount(decimals, keep));
	}
	auto zeros = 0;
	for (auto i = dot + 1; i < full.size() && full[i] == '0'; ++i) {
		++zeros;
	}
	return QString::fromStdString(units.toAmount(decimals, zeros + 4));
}

[[nodiscard]] QString FormatNumber(double value) {
	if (value <= 0.) {
		return u"0"_q;
	} else if (value >= 1000.) {
		return QString::number(value, 'f', 2);
	} else if (value >= 1.) {
		return QString::number(value, 'f', 4);
	}
	auto digits = 4;
	auto scaled = value;
	while (scaled < 1. && digits < 18) {
		scaled *= 10.;
		++digits;
	}
	auto result = QString::number(value, 'f', digits);
	while (result.endsWith('0')) {
		result.chop(1);
	}
	return result;
}

struct TokenView {
	QString master;
	QString symbol;
	QString name;
	int decimals = kGramDecimals;
	QImage image;
	BigUint balance;
	bool balanceKnown = false;
	bool metaKnown = false;
	double priceUsd = 0.;
	bool marketRequested = false;
	bool bonding = false; // still on its launchpad curve
	QString pad;
};

[[nodiscard]] QString L(const QString &english, const char *russian) {
	return Tokens::Localized(english, russian);
}

void SetDisabledLook(not_null<Ui::RoundButton*> button, bool disabled) {
	if (disabled) {
		button->clearState();
	}
	button->setDisabled(disabled);
	button->setAttribute(Qt::WA_TransparentForMouseEvents, disabled);
	const auto &st = button->st();
	button->setTextFgOverride(disabled
		? std::make_optional(anim::color(st.textBg, st.textFg, 0.5))
		: std::nullopt);
}

void PaintTokenImage(QPainter &p, QRect rect, const QImage &image) {
	if (!image.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(rect, image);
	} else {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect);
	}
}

// Logo, symbol and a small down chevron; a soft pill shows on hover only,
// so at rest the chip reads as plain content of the card.
class TokenChip final : public Ui::AbstractButton {
public:
	explicit TokenChip(QWidget *parent) : AbstractButton(parent) {
		setToken(QString(), QImage());
	}

	void setToken(const QString &symbol, const QImage &image) {
		_placeholder = false;
		_symbol = symbol.isEmpty() ? u"..."_q : symbol;
		_image = image;
		relayout();
	}
	// No token yet: accent text instead of the logo and symbol.
	void setPlaceholder(const QString &text) {
		_placeholder = true;
		_symbol = text;
		_image = QImage();
		relayout();
	}

private:
	void relayout() {
		const auto &font = st::walletSwapSymbolFont;
		const auto logo = _placeholder
			? style::ConvertScale(12)
			: st::walletSwapChipHeight;
		resize(
			logo
				+ style::ConvertScale(14)
				+ font->width(_symbol)
				+ st::walletSwapChipArrow.width(),
			st::walletSwapChipHeight);
		update();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (isOver() || isDown()) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			const auto radius = height() / 2.;
			p.drawRoundedRect(rect(), radius, radius);
		}
		const auto size = st::walletSwapChipLogo;
		const auto inset = (height() - size) / 2;
		if (!_placeholder) {
			PaintTokenImage(p, QRect(inset, inset, size, size), _image);
		}
		const auto &font = st::walletSwapSymbolFont;
		p.setFont(font);
		if (_symbol == u"USDT"_q) {
			p.setPen(QColor(50, 206, 191));
		} else {
			p.setPen(_placeholder ? st::windowActiveTextFg : st::windowBoldFg);
		}
		const auto textLeft = _placeholder
			? style::ConvertScale(12)
			: (inset + size + style::ConvertScale(8));
		p.drawText(
			textLeft,
			(height() - font->height) / 2 + font->ascent,
			_symbol);
		const auto &arrow = st::walletSwapChipArrow;
		arrow.paint(
			p,
			textLeft + font->width(_symbol) + style::ConvertScale(4),
			(height() - arrow.height()) / 2,
			width());
	}

	QString _symbol;
	QImage _image;
	bool _placeholder = false;

};

// One side of the pair on a rounded plate: caption and balance on top,
// token chip and the amount in one row, the dollar value under the amount.
class SideCard final : public Ui::RpWidget {
public:
	SideCard(QWidget *parent, bool paying)
	: RpWidget(parent)
	, _shadow(st::walletInfoIslandShadow)
	, _extend(_shadow.extend())
	, _chip(Ui::CreateChild<TokenChip>(this))
	, _balance(Ui::CreateChild<Ui::FlatLabel>(
		this,
		QString(),
		st::walletSwapBalanceLabel)) {
		if (paying) {
			_field = Ui::CreateChild<Ui::InputField>(
				this,
				st::walletSwapAmountField,
				rpl::single(u"0"_q));
		} else {
			_amount = Ui::CreateChild<Ui::FlatLabel>(
				this,
				u"0"_q,
				st::walletSwapAmountLabel);
			_amount->setTextColorOverride(st::windowSubTextFg->c);
		}
		resize(width(), countHeight());
	}

	[[nodiscard]] not_null<TokenChip*> chip() const {
		return _chip;
	}
	[[nodiscard]] Ui::InputField *field() const {
		return _field;
	}
	[[nodiscard]] not_null<Ui::FlatLabel*> balance() const {
		return _balance;
	}
	void setCaption(const QString &caption) {
		_caption = caption;
		update();
	}
	void setAmount(const QString &amount, bool placeholder) {
		if (_amount) {
			_amount->setText(amount);
			_amount->setTextColorOverride(placeholder
				? std::make_optional(st::windowSubTextFg->c)
				: std::nullopt);
			layout();
		}
	}
	void setValue(const QString &usd, const QString &impact, bool bad) {
		_usd = usd;
		_impact = impact;
		_impactBad = bad;
		update();
	}
	void relayout() {
		layout();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return countHeight();
	}

	void resizeEvent(QResizeEvent *e) override {
		RpWidget::resizeEvent(e);
		layout();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto plate = rect().marginsRemoved(_extend);
		Dialogs::PaintPillBackground(
			p,
			_shadow,
			plate,
			st::walletSwapCardRadius);
		const auto &padding = st::walletSwapCardPadding;
		const auto &font = st::walletSwapCaptionFont;
		p.setFont(font);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			plate.x() + padding.left(),
			plate.y() + padding.top() + font->ascent,
			_caption);
		const auto bottom = plate.y() + plate.height() - padding.bottom();
		const auto baseline = bottom - font->height + font->ascent;
		auto x = plate.x() + plate.width() - padding.right();
		if (!_impact.isEmpty()) {
			p.setPen(_impactBad ? st::boxTextFgError : st::windowSubTextFg);
			x -= font->width(_impact);
			p.drawText(x, baseline, _impact);
			x -= font->spacew * 2;
		}
		if (!_usd.isEmpty()) {
			p.setPen(st::windowSubTextFg);
			x -= font->width(_usd);
			p.drawText(x, baseline, _usd);
		}
	}

private:
	[[nodiscard]] int countHeight() const {
		const auto &padding = st::walletSwapCardPadding;
		const auto line = st::walletSwapCaptionFont->height;
		return _extend.top()
			+ padding.top()
			+ line
			+ style::ConvertScale(6)
			+ st::walletSwapChipHeight
			+ style::ConvertScale(2)
			+ line
			+ padding.bottom()
			+ _extend.bottom();
	}

	void layout() {
		const auto plate = rect().marginsRemoved(_extend);
		const auto &padding = st::walletSwapCardPadding;
		const auto line = st::walletSwapCaptionFont->height;
		const auto left = plate.x() + padding.left();
		const auto right = plate.x() + plate.width() - padding.right();
		const auto rowTop = plate.y() + padding.top() + line
			+ style::ConvertScale(6);
		_balance->resizeToNaturalWidth(std::max(right - left, 1));
		_balance->moveToLeft(
			right - _balance->width(),
			plate.y() + padding.top() + (line - _balance->height()) / 2,
			width());
		// The chip's hover pill reaches past the text column on the left.
		const auto chipInset = (st::walletSwapChipHeight
			- st::walletSwapChipLogo) / 2;
		_chip->moveToLeft(left - chipInset, rowTop, width());
		const auto amountLeft = left - chipInset + _chip->width()
			+ style::ConvertScale(12);
		const auto available = std::max(right - amountLeft, 1);
		if (_field) {
			_field->resize(available, st::walletSwapChipHeight);
			_field->moveToLeft(amountLeft, rowTop, width());
		} else if (_amount) {
			_amount->resizeToNaturalWidth(available);
			_amount->moveToLeft(
				right - _amount->width(),
				rowTop + (st::walletSwapChipHeight - _amount->height()) / 2,
				width());
		}
	}

	Ui::BoxShadow _shadow;
	QMargins _extend;
	const not_null<TokenChip*> _chip;
	const not_null<Ui::FlatLabel*> _balance;
	Ui::InputField *_field = nullptr;
	Ui::FlatLabel *_amount = nullptr;
	QString _caption;
	QString _usd;
	QString _impact;
	bool _impactBad = false;

};

// The round accent button on the seam between the two cards. A ring of the
// box background separates it from both plates; the arrows turn half a
// circle on every switch.
class FlipButton final : public Ui::AbstractButton {
public:
	explicit FlipButton(QWidget *parent) : AbstractButton(parent) {
		const auto side = st::walletSwapFlipSize
			+ 2 * st::walletSwapFlipBorder;
		resize(side, side);
		_spin.init([=](crl::time now) {
			update();
			return !anim::Disabled();
		});
	}

	void setSwapping(bool active) {
		if (active && !anim::Disabled()) {
			_spin.start();
		} else {
			_spin.stop();
		}
		update();
	}

	void turn() {
		const auto from = _target;
		_target += 180.;
		_rotation.start(
			[=] { update(); },
			from,
			_target,
			crl::time(220),
			anim::easeOutCubic);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect());
		const auto border = st::walletSwapFlipBorder;
		const auto inner = rect().marginsRemoved(
			{ border, border, border, border });
		p.setBrush(isOver() ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawEllipse(inner);

		const auto angle = _spin.animating()
			? ((crl::now() - _spin.started()) % kSwapTurn) * (360. / kSwapTurn)
			: _rotation.value(_target);
		p.translate(QRectF(inner).center());
		p.rotate(angle);
		auto pen = QPen(st::activeButtonFg->c);
		pen.setWidthF(style::ConvertScaleExact(1.8));
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		const auto u = style::ConvertScaleExact(1.);
		const auto h = 6. * u;
		const auto gap = 3. * u;
		const auto head = 2.6 * u;
		// Down arrow on the left, up arrow on the right.
		p.drawLine(QPointF(-gap, -h), QPointF(-gap, h));
		p.drawLine(QPointF(-gap, h), QPointF(-gap - head, h - head));
		p.drawLine(QPointF(-gap, h), QPointF(-gap + head, h - head));
		p.drawLine(QPointF(gap, h), QPointF(gap, -h));
		p.drawLine(QPointF(gap, -h), QPointF(gap - head, -h + head));
		p.drawLine(QPointF(gap, -h), QPointF(gap + head, -h + head));
	}

	Ui::Animations::Basic _spin;
	Ui::Animations::Simple _rotation;
	float64 _target = 0.;

};

class SwapShine final : public Ui::RpWidget {
public:
	explicit SwapShine(QWidget *parent) : RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		hide();
		_animation.init([=](crl::time) {
			update();
			return !anim::Disabled();
		});
	}

	void start(QString text, QString amount = {}, QImage image = {}) {
		_text = std::move(text);
		_amount = std::move(amount);
		_image = std::move(image);
		_firstPaint = 0;
		show();
		raise();
		if (!anim::Disabled()) {
			_animation.start();
		}
		update();
	}

	void stop() {
		_animation.stop();
		hide();
	}

	[[nodiscard]] crl::time remainingTurn() const {
		if (anim::Disabled()) {
			return 0;
		}
		const auto elapsed = _firstPaint ? (crl::now() - _firstPaint) : 0;
		return std::max(crl::time(0), kSwapTurn - elapsed);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto now = crl::now();
		if (!_firstPaint) {
			_firstPaint = now;
		}
		const auto radius = height() / 2.;
		const auto bounds = QRectF(rect());
		p.setPen(Qt::NoPen);
		p.setBrush(st::activeButtonBg);
		p.drawRoundedRect(bounds, radius, radius);
		if (!anim::Disabled()) {
			const auto elapsed = now - _firstPaint;
			const auto progress = _amount.isEmpty()
				? (elapsed % kSwapTurn) / float64(kSwapTurn)
				: std::min(elapsed / float64(kSwapFinish), 1.);
			const auto spread = width() * .42;
			const auto x = (width() + 2. * spread) * progress - spread;
			auto gradient = QLinearGradient(x - spread, 0., x + spread, height());
			gradient.setColorAt(0., QColor(255, 255, 255, 0));
			gradient.setColorAt(.5, QColor(255, 255, 255, _amount.isEmpty() ? 56 : 92));
			gradient.setColorAt(1., QColor(255, 255, 255, 0));
			p.setBrush(gradient);
			p.drawRoundedRect(bounds, radius, radius);
		}
		p.setFont(st::semiboldFont);
		p.setPen(st::activeButtonFg);
		if (_amount.isEmpty()) {
			p.drawText(rect(), Qt::AlignCenter, _text);
			return;
		}
		const auto t = anim::Disabled()
			? 1.
			: std::clamp((now - _firstPaint - 480) / 280., 0., 1.);
		const auto progress = t * t * (3. - 2. * t);
		const auto shift = height() * .55;
		if (progress < 1.) {
			p.setOpacity(1. - progress);
			p.drawText(rect().translated(0, -int(shift * progress)), Qt::AlignCenter, _text);
		}
		if (progress > 0.) {
			p.setOpacity(progress);
			p.translate(0., shift * (1. - progress));
			const auto size = _image.isNull() ? 0 : style::ConvertScale(24);
			const auto inset = size ? size + style::ConvertScale(6) : 0;
			const auto &font = st::semiboldFont;
			const auto label = font->elided(
				_amount,
				std::max(0, width() - height() - inset));
			const auto left = (width() - inset - font->width(label)) / 2;
			if (size) {
				PaintTokenImage(p, QRect(left, (height() - size) / 2, size, size), _image);
			}
			p.drawText(left + inset, (height() - font->height) / 2 + font->ascent, label);
		}
	}

	Ui::Animations::Basic _animation;
	QString _text;
	QString _amount;
	QImage _image;
	crl::time _firstPaint = 0;
};

// A row of the details plate: menu icon, label, value and a chevron.
class DetailRow final : public Ui::RippleButton {
public:
	DetailRow(QWidget *parent, const style::icon &icon)
	: RippleButton(parent, st::defaultRippleAnimation)
	, _icon(icon) {
		resize(width(), st::walletSwapRowHeight);
	}

	void setText(
			const QString &label,
			const QString &value,
			const QString &good = QString()) {
		_label = label;
		_value = value;
		_good = good;
		update();
	}
	void setChevronAngle(float64 angle) {
		_chevron = angle;
		update();
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		paintRipple(p, 0, 0);
		_icon.paint(
			p,
			st::walletSwapRowIconLeft,
			(height() - _icon.height()) / 2,
			width());
		const auto &chevron = st::walletSwapRowChevron;
		const auto chevronLeft = width()
			- st::walletSwapRowRight
			- chevron.width();
		p.save();
		p.translate(
			chevronLeft + chevron.width() / 2.,
			height() / 2.);
		p.rotate(_chevron);
		chevron.paint(
			p,
			-chevron.width() / 2,
			-chevron.height() / 2,
			chevron.width());
		p.restore();
		auto right = chevronLeft - style::ConvertScale(6);
		const auto left = st::walletSwapRowTextLeft;
		const auto baseline = (height() - st::normalFont->height) / 2
			+ st::normalFont->ascent;
		p.setFont(st::normalFont);
		auto takenGood = 0;
		if (!_good.isEmpty()) {
			const auto good = u" · "_q + _good;
			takenGood = st::semiboldFont->width(_good)
				+ st::normalFont->width(u" · "_q);
			p.setFont(st::semiboldFont);
			p.setPen(st::boxTextFgGood);
			p.drawText(
				right - st::semiboldFont->width(_good),
				baseline,
				_good);
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				right - takenGood,
				baseline,
				u" · "_q);
			right -= takenGood;
		}
		const auto valueWidth = std::min(
			st::normalFont->width(_value),
			std::max(right - left - style::ConvertScale(80), 0));
		p.setPen(st::windowSubTextFg);
		p.drawText(
			right - valueWidth,
			baseline,
			st::normalFont->elided(_value, valueWidth));
		p.setPen(st::windowBoldFg);
		p.drawText(
			left,
			baseline,
			st::normalFont->elided(
				_label,
				std::max(right - valueWidth - style::ConvertScale(8) - left, 0)));
	}

	const style::icon &_icon;
	QString _label;
	QString _value;
	QString _good;
	float64 _chevron = 0.;

};

// Rounded plate for the details rows with thin separators between them.
class DetailsPlate final : public Ui::VerticalLayout {
public:
	explicit DetailsPlate(QWidget *parent)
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

// A venue that lost to the best one, under the expanded route row.
class VenueRow final : public Ui::RpWidget {
public:
	VenueRow(QWidget *parent, QString name, QString amount)
	: RpWidget(parent)
	, _name(std::move(name))
	, _amount(std::move(amount)) {
		resize(width(), st::walletSwapVenueHeight);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &font = st::walletSwapCaptionFont;
		const auto baseline = (height() - font->height) / 2 + font->ascent;
		const auto right = width()
			- st::walletSwapRowRight
			- st::walletSwapRowChevron.width()
			- style::ConvertScale(6);
		p.setFont(font);
		p.setPen(st::windowSubTextFg);
		p.drawText(st::walletSwapRowTextLeft, baseline, _name);
		p.drawText(right - font->width(_amount), baseline, _amount);
	}

	QString _name;
	QString _amount;

};

// One row of the token picker: logo, symbol over the name on the left,
// balance over its dollar value (own tokens) or price over the 24h change
// (search results) on the right.
struct PickerEntry {
	QString title;
	QString subtitle;
	QString rightTop;
	QString rightBottom;
	std::optional<bool> rightBottomUp;
	QImage image;
	bool verified = false;
};

class TokenRow final : public Ui::RippleButton {
public:
	TokenRow(QWidget *parent, PickerEntry entry)
	: RippleButton(parent, st::defaultRippleAnimation)
	, _entry(std::move(entry)) {
		resize(width(), st::walletSwapTokenRowHeight);
	}

	void setImage(QImage image) {
		_entry.image = std::move(image);
		update();
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (isOver()) {
			p.fillRect(rect(), st::windowBgRipple);
		}
		paintRipple(p, 0, 0);
		const auto size = st::walletSwapTokenLogo;
		const auto left = st::walletSwapCardMargin.left()
			+ st::walletSwapCardPadding.left();
		PaintTokenImage(
			p,
			QRect(left, (height() - size) / 2, size, size),
			_entry.image);
		const auto textLeft = left + size + style::ConvertScale(12);
		const auto right = width()
			- st::walletSwapCardMargin.right()
			- st::walletSwapCardPadding.right();
		const auto sideWidth = std::max(
			st::semiboldFont->width(_entry.rightTop),
			st::normalFont->width(_entry.rightBottom));
		const auto textWidth = std::max(
			right - textLeft - sideWidth - style::ConvertScale(8),
			0);
		const auto top = (height()
			- st::semiboldFont->height
			- st::normalFont->height) / 2;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		const auto badge = _entry.verified ? style::ConvertScale(16) : 0;
		const auto badgeSkip = _entry.verified ? style::ConvertScale(4) : 0;
		const auto title = st::semiboldFont->elided(
			_entry.title,
			std::max(textWidth - badge - badgeSkip, 0));
		p.drawText(
			textLeft,
			top + st::semiboldFont->ascent,
			title);
		if (_entry.verified) {
			Tokens::PaintVerifiedBadge(
				p,
				textLeft + st::semiboldFont->width(title) + badgeSkip,
				top + (st::semiboldFont->height - badge) / 2,
				badge);
		}
		if (!_entry.rightTop.isEmpty()) {
			p.drawText(
				right - st::semiboldFont->width(_entry.rightTop),
				top + st::semiboldFont->ascent,
				_entry.rightTop);
		}
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto second = top + st::semiboldFont->height
			+ st::normalFont->ascent;
		p.drawText(
			textLeft,
			second,
			st::normalFont->elided(_entry.subtitle, textWidth));
		if (!_entry.rightBottom.isEmpty()) {
			if (_entry.rightBottomUp) {
				p.setPen(*_entry.rightBottomUp
					? st::boxTextFgGood
					: st::boxTextFgError);
			}
			p.drawText(
				right - st::normalFont->width(_entry.rightBottom),
				second,
				_entry.rightBottom);
		}
	}

	PickerEntry _entry;

};

// Section caption ("Your tokens") or a plain grey note in the picker.
class PickerLine final : public Ui::RpWidget {
public:
	PickerLine(QWidget *parent, QString text, bool section)
	: RpWidget(parent)
	, _text(std::move(text))
	, _section(section) {
		resize(
			width(),
			style::ConvertScale(section ? 34 : 44));
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &font = _section ? st::semiboldFont : st::normalFont;
		p.setFont(font);
		p.setPen(_section ? st::windowActiveTextFg : st::windowSubTextFg);
		const auto left = st::walletSwapCardMargin.left()
			+ st::walletSwapCardPadding.left();
		const auto baseline = _section
			? (height() - style::ConvertScale(8) - font->height
				+ font->ascent)
			: ((height() - font->height) / 2 + font->ascent);
		p.drawText(left, baseline, font->elided(_text, width() - 2 * left));
	}

	QString _text;
	bool _section = false;

};

struct SwapState {
	explicit SwapState(not_null<Main::Session*> session)
	: router(session) {
	}

	Swap::Router router;
	QString pay;
	QString get;
	base::flat_map<QString, TokenView> tokens;
	rpl::event_stream<> tokensChanged;
	std::vector<Quote> quotes;
	uint64 revision = 0;
	uint64 previewOwner = 0;
	crl::time quotedAt = 0;
	QString owner;
	QString review;
	std::string operationId;
	std::shared_ptr<const PreparedSend> prepared;
	rpl::lifetime keyLifetime;
	bool sending = false;
	bool submitted = false;
	bool retry = false;
	bool routesDirty = false;
	base::Timer expire;
	BigUint offer;
	bool offerValid = false;
	bool quoting = false;
	int slippageBps = kDefaultSlippageBps;
	base::Timer quoteTimer;
	base::unique_qptr<Ui::PopupMenu> menu;
	bool building = false;
};

void LoadToken(
		not_null<Main::Session*> session,
		not_null<SwapState*> state,
		const QString &master,
		QPointer<QWidget> guard) {
	if (master.isEmpty()) {
		return;
	}
	auto &token = state->tokens[master];
	if (token.master.isEmpty()) {
		token.master = master;
		if (IsGram(master)) {
			token.symbol = u"GRAM"_q;
			token.name = u"Gram"_q;
			token.decimals = kGramDecimals;
			token.metaKnown = true;
			token.balance = BigUint(uint64_t(
				std::max(session->wallet().balanceNano(), int64(0))));
			token.balanceKnown = true;
		}
	}
	if (!token.marketRequested) {
		token.marketRequested = true;
		Tokens::RequestToken(session, master, [=](
				Tokens::TokenMeta meta,
				Tokens::TokenMarket market) {
			if (!guard) {
				return;
			}
			auto &entry = state->tokens[master];
			if (!entry.metaKnown) {
				entry.symbol = meta.symbol;
				entry.name = meta.name;
				entry.decimals = meta.decimals;
				entry.metaKnown = true;
			}
			if (market.valid) {
				entry.priceUsd = market.priceUsd;
			}
			entry.bonding = market.bonding;
			entry.pad = market.pad;
			state->tokensChanged.fire({});
		});
	}
	if (token.image.isNull()) {
		Tokens::RequestTokenImage(
			session,
			master,
			st::walletSwapTokenLogo,
			[=](QImage image) {
				if (!guard) {
					return;
				}
				state->tokens[master].image = std::move(image);
				state->tokensChanged.fire({});
			});
	}
}

void LoadBalances(
		not_null<Main::Session*> session,
		not_null<SwapState*> state,
		QPointer<QWidget> guard) {
	Tokens::RequestBalances(session, [=](
			std::vector<Tokens::TokenBalance> list) {
		if (!guard) {
			return;
		}
		for (const auto &entry : list) {
			const auto units = BigUint::FromDecimal(
				entry.balanceUnits.toStdString());
			auto &token = state->tokens[entry.meta.master];
			token.master = entry.meta.master;
			token.symbol = entry.meta.symbol;
			token.name = entry.meta.name;
			token.decimals = entry.meta.decimals;
			token.metaKnown = true;
			token.balance = units.value_or(BigUint());
			token.balanceKnown = units.has_value();
			LoadToken(session, state, entry.meta.master, guard);
		}
		state->tokensChanged.fire({});
	}, false);
}

struct PickerSearch {
	base::Timer timer;
	QString pending;       // query waiting for the debounce
	QString query;         // query of `results`
	std::vector<Tokens::TokenSearchResult> results;
	bool searching = false;
	int requestId = 0;
	base::flat_map<QString, QImage> images;
	base::flat_set<QString> imagesRequested;
	base::flat_map<QString, QPointer<TokenRow>> rows;
};

[[nodiscard]] PickerEntry OwnEntry(const TokenView &token) {
	auto result = PickerEntry();
	result.title = token.symbol.isEmpty() ? token.name : token.symbol;
	result.subtitle = token.name.isEmpty() ? token.symbol : token.name;
	result.image = token.image;
	if (token.balanceKnown) {
		result.rightTop = FormatUnits(token.balance, token.decimals);
		if (token.priceUsd > 0.) {
			result.rightBottom = Tokens::FormatUsd(
				token.balance.toDouble()
					/ std::pow(10., token.decimals)
					* token.priceUsd);
		}
	}
	return result;
}

[[nodiscard]] PickerEntry SearchEntry(
		const Tokens::TokenSearchResult &found,
		const QImage &image) {
	auto result = PickerEntry();
	result.title = found.meta.symbol.isEmpty()
		? found.meta.name
		: found.meta.symbol;
	result.subtitle = found.meta.name.isEmpty()
		? found.meta.symbol
		: found.meta.name;
	result.image = image;
	if (found.market.priceUsd > 0.) {
		result.rightTop = Tokens::FormatPrice(found.market.priceUsd);
		result.rightBottom = Tokens::FormatChange(
			found.market.change24hPct);
		result.rightBottomUp = (found.market.change24hPct >= 0.);
	}
	return result;
}

void ShowTokenPicker(
		std::shared_ptr<Main::SessionShow> show,
		not_null<SwapState*> state,
		QPointer<QWidget> guard,
		Fn<void(QString)> chosen) {
	const auto session = &show->session();
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setStyle(st::walletSwapBox);
		box->setWidth(st::boxWideWidth);
		box->setTitle(rpl::single(
			L(tr::lng_gram_swap_choose(tr::now), "Выберите токен")));
		box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
		const auto search = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::walletSwapSearchField,
				rpl::single(L(
					u"Ticker, name or address"_q,
					"Тикер, название или адрес"))),
			st::walletSwapSearchMargin);
		const auto list = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins());
		Ui::AddSkip(box->verticalLayout(), st::walletSwapCardsSkip);

		const auto found = box->lifetime().make_state<PickerSearch>();
		const auto pick = [=](
				const QString &master,
				const Tokens::TokenSearchResult *meta) {
			if (meta && guard) {
				// Show the symbol and logo right away, LoadToken() then
				// fetches the decimals before any quote is requested.
				auto &token = state->tokens[master];
				if (token.master.isEmpty()) {
					token.master = master;
				}
				if (!token.metaKnown) {
					token.symbol = meta->meta.symbol;
					token.name = meta->meta.name;
				}
				if (token.image.isNull()) {
					const auto i = found->images.find(master);
					if (i != end(found->images)) {
						token.image = i->second;
					}
				}
				if (token.priceUsd <= 0.) {
					token.priceUsd = meta->market.priceUsd;
				}
			}
			chosen(master);
			box->closeBox();
		};
		const auto rebuild = [=] {
			const auto query = search->getLastText().trimmed();
			auto lower = query.toLower();
			while (lower.startsWith('$')) {
				lower = lower.mid(1);
			}
			const auto address = Tokens::NormalizeAddress(query);
			if (!address.isEmpty()
				&& !state->tokens.contains(address)
				&& guard) {
				LoadToken(session, state, address, guard);
			}
			list->clear();
			found->rows.clear();

			// Own tokens: GRAM, non-zero balances and the current pair.
			auto ordered = std::vector<QString>();
			for (const auto &[master, token] : state->tokens) {
				if (IsGram(master)) {
					continue;
				}
				const auto own = (token.balanceKnown
					&& BigUint() < token.balance)
					|| (master == state->pay)
					|| (master == state->get)
					|| (master == address);
				if (own) {
					ordered.push_back(master);
				}
			}
			const auto value = [&](const QString &master) {
				const auto &token = state->tokens[master];
				return token.balanceKnown
					? (token.balance.toDouble()
						/ std::pow(10., token.decimals)
						* token.priceUsd)
					: 0.;
			};
			ranges::sort(ordered, [&](const QString &a, const QString &b) {
				return value(a) > value(b);
			});
			ordered.insert(begin(ordered), GramMaster());
			auto shown = base::flat_set<QString>();
			for (const auto &master : ordered) {
				const auto i = state->tokens.find(master);
				if (i == end(state->tokens)) {
					continue;
				}
				const auto &token = i->second;
				const auto matches = Tokens::IsUsdtTicker(query)
					? (master == QString::fromLatin1(Tokens::kUsdtMaster))
					: lower.isEmpty()
					|| (master == address)
					|| token.symbol.toLower().contains(lower)
					|| token.name.toLower().contains(lower);
				if (!matches || !token.metaKnown) {
					continue;
				}
				if (shown.empty()) {
					list->add(object_ptr<PickerLine>(
						list,
						L(u"Your tokens"_q, "Ваши токены"),
						true));
				}
				shown.emplace(master);
				const auto row = list->add(
					object_ptr<TokenRow>(list, [&] {
						auto entry = OwnEntry(token);
						entry.verified = Tokens::IsVerified(session, master);
						return entry;
					}()),
					style::margins());
				row->setClickedCallback([=] { pick(master, nullptr); });
			}

			// Everything else on TON, from the gramcore search.
			if (!lower.isEmpty() && address.isEmpty()
				&& !(Tokens::IsUsdtTicker(query) && !shown.empty())) {
				list->add(object_ptr<PickerLine>(
					list,
					L(u"All tokens"_q, "Все токены"),
					true));
				const auto fresh = (found->query == query);
				if (!fresh) {
					list->add(object_ptr<PickerLine>(
						list,
						L(u"Searching…"_q, "Ищем\xe2\x80\xa6"),
						false));
				} else {
					auto added = 0;
					for (const auto &result : found->results) {
						const auto master = result.meta.master;
						if (shown.contains(master)) {
							continue;
						}
						const auto i = found->images.find(master);
						const auto row = list->add(
							object_ptr<TokenRow>(
								list,
								[&] {
									auto entry = SearchEntry(
										result,
										(i != end(found->images))
											? i->second
											: QImage());
									entry.verified = Tokens::IsVerified(
										session,
										master);
									return entry;
								}()),
							style::margins());
						found->rows[master] = row;
						const auto copy = result;
						row->setClickedCallback([=] {
							pick(master, &copy);
						});
						++added;
						if (found->imagesRequested.emplace(master).second) {
							Tokens::RequestTokenImage(
								session,
								master,
								st::walletSwapTokenLogo,
								crl::guard(box, [=](QImage image) {
									found->images[master] = image;
									const auto j = found->rows.find(master);
									if (j != end(found->rows) && j->second) {
										j->second->setImage(image);
									}
								}));
						}
					}
					if (!added) {
						list->add(object_ptr<PickerLine>(
							list,
							L(u"Nothing found"_q, "Ничего не нашлось"),
							false));
					}
					// Ticker search hides unverified look-alikes.
					list->add(object_ptr<PickerLine>(
						list,
						L(
							u"Only verified tokens are shown. "
							"Paste an address to find any token."_q,
							"Показаны только проверенные токены. "
							"Вставьте адрес, чтобы найти любой."),
						false));
				}
			}
			list->resizeToWidth(box->verticalLayout()->width());
		};
		found->timer.setCallback([=] {
			const auto query = found->pending;
			const auto id = ++found->requestId;
			Tokens::SearchTokens(session, query, crl::guard(box, [=](
					std::vector<Tokens::TokenSearchResult> results) {
				if (id != found->requestId) {
					return;
				}
				found->query = query;
				found->results = std::move(results);
				rebuild();
			}));
		});
		search->changes() | rpl::on_next([=] {
			const auto query = search->getLastText().trimmed();
			auto bare = query;
			while (bare.startsWith('$')) {
				bare = bare.mid(1);
			}
			if (!bare.isEmpty()
				&& Tokens::NormalizeAddress(query).isEmpty()
				&& found->query != query) {
				found->pending = query;
				found->timer.callOnce(Tokens::IsUsdtTicker(query) ? 0 : 120);
			} else {
				found->timer.cancel();
				++found->requestId;
			}
			rebuild();
		}, search->lifetime());
		state->tokensChanged.events() | rpl::on_next([=] {
			rebuild();
		}, box->lifetime());
		Tokens::VerifiedListReady(session) | rpl::on_next([=] {
			rebuild();
		}, box->lifetime());
		rebuild();
		box->setFocusCallback([=] { search->setFocusFast(); });
	}));
}

[[nodiscard]] std::shared_ptr<const TonConnectTransfer> BuildTransfer(
		const std::vector<SwapPayloads::Message> &outgoing,
		const std::string &operationId) {
	auto messages = std::vector<engine::SendMessage>();
	for (const auto &message : outgoing) {
		messages.push_back(engine::SendMessage{
			.destination = Gram::CellKit::FormatAddress(message.to, true),
			.amount = engine::SendAmount(engine::SendAmount::kExact{
				.nanograms = message.value.toDecimal(),
			}),
			.body = engine::SendMessageBody(
				engine::SendMessageBody::kRawPayload{
					.boc = Gram::CellKit::BocBase64(message.body),
				}),
			.bounce = true,
			.state_init = std::nullopt,
		});
	}
	const auto request = engine::SendRequest{
		.operation_id = operationId,
		.force = false,
		.intent = engine::SendIntent{
			.expiration = engine::SendExpiration(
				engine::SendExpiration::kEngineDefault{}),
			.messages = std::move(messages),
		},
	};
	auto converted = TonConnectTransferFromEngine(request);
	return converted
		? std::make_shared<const TonConnectTransfer>(std::move(*converted))
		: nullptr;
}

void ShowTransactionConfirm(
		std::shared_ptr<Main::SessionShow> show,
		const std::vector<SwapPayloads::Message> &outgoing,
		QString name,
		QString domain,
		QString owner,
		Fn<void()> sent) {
	const auto session = &show->session();
	const auto operationId = QUuid::createUuid().toString(
		QUuid::WithoutBraces).toStdString();
	const auto transfer = BuildTransfer(outgoing, operationId);
	if (!transfer) {
		show->showToast(tr::lng_gram_swap_failed(tr::now));
		return;
	}

	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		struct Flow {
			rpl::variable<TonConnectRequestBoxState> state;
			rpl::lifetime previewLifetime;
			rpl::lifetime idle;
			rpl::lifetime keyLifetime;
			std::shared_ptr<const PreparedSend> prepared;
			uint64 owner = 0;
			bool busy = false;
			Fn<void()> preview;
		};
		const auto flow = box->lifetime().make_state<Flow>();
		flow->state = TonConnectRequestBoxState{
			.phase = TonConnectRequestPhase::Confirm,
			.name = name,
			.domain = domain,
			.transfer = transfer,
			.feeLoading = true,
		};
		flow->owner = session->wallet().createPreviewOwner(
			flow->previewLifetime);
		const auto weak = QPointer<QWidget>(box.get());
		flow->preview = [=] {
			session->wallet().estimateTonConnect(
				flow->owner,
				transfer,
				crl::guard(box, [=](FeeResult result) {
					if (flow->busy) {
						return;
					}
					flow->prepared = ApplyTonConnectPreview(
						session,
						std::move(result),
						flow->state,
						flow->idle,
						[=] { flow->preview(); });
				}));
		};
		const auto setBusy = [=](bool busy, QString error = QString()) {
			flow->busy = busy;
			auto now = flow->state.current();
			now.busy = busy;
			now.error = error;
			flow->state = std::move(now);
		};
		const auto confirm = [=] {
			if (flow->busy || !flow->prepared) {
				return;
			}
			setBusy(true);
			AcquireWalletKey(
				show,
				[=] { return weak != nullptr; },
				flow->keyLifetime,
				crl::guard(box, [=](KeyAuthorization auth) {
					if (!auth.grant) {
						setBusy(false);
						return;
					}
					auto &wallet = session->wallet();
					if (!owner.isEmpty() && wallet.addressFriendly(true) != owner) {
						setBusy(false, L(tr::lng_gram_transfer_error(tr::now),
							"Проверьте кошелёк, баланс токена и GRAM для комиссии."));
						return;
					}
					const auto refusal = wallet.sendRefusal(
						flow->prepared,
						auth);
					if (refusal != SendError::None) {
						setBusy(false, SendErrorText(
							refusal,
							TransferMinNanos(session)));
						return;
					}
					wallet.sendTonConnect(
						std::move(auth),
						flow->prepared,
						TonConnectSendLink{
							.operationId = operationId,
							.handoff = [](const QString &) { return true; },
						},
						crl::guard(box, [=](TonConnectSendResult result) {
							if (result.error == SendError::None
								&& !result.signedBoc.isEmpty()) {
								show->showToast(
									owner.isEmpty()
										? tr::lng_gram_swap_sent(tr::now)
										: L(tr::lng_gram_transfer_sent(tr::now),
											"Перевод отправлен."));
								box->closeBox();
								if (sent) {
									sent();
								}
								return;
							}
							setBusy(false, SendErrorText(
								result.error,
								TransferMinNanos(session)));
						}),
						[=](SendError error) {
							if (error == SendError::KeyChanged
								&& show->valid()) {
								ShowWalletKeyChanged(show);
							}
						});
				}));
		};
		TonConnectRequestBox(box, TonConnectRequestBoxArgs{
			.session = session,
			.state = flow->state.value(),
			.confirm = confirm,
			.decline = [=] { box->closeBox(); },
		});
		flow->preview();
	}));
}

void SwapBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		QString pay,
		QString get) {
	const auto session = &show->session();
	box->setStyle(st::walletSwapBox);
	box->setWidth(st::boxWideWidth);
	box->setTitle(rpl::single(L(tr::lng_gram_swap_title(tr::now), "Обмен")));
	const auto russian = (L(u"en"_q, "ru") == u"ru"_q);

	const auto state = box->lifetime().make_state<SwapState>(session);
	state->previewOwner = session->wallet().createPreviewOwner(box->lifetime());
	state->pay = pay.isEmpty() ? GramMaster() : pay;
	state->get = get;
	if (state->get == state->pay) {
		state->get = QString();
	}
	const auto guard = QPointer<QWidget>(box.get());
	LoadToken(session, state, state->pay, guard);
	LoadToken(session, state, state->get, guard);
	LoadToken(session, state, GramMaster(), guard);
	LoadBalances(session, state, guard);

	const auto container = box->verticalLayout();
	const auto token = [=](const QString &master) -> const TokenView* {
		const auto i = state->tokens.find(master);
		return (i != end(state->tokens)) ? &i->second : nullptr;
	};

	// Plates paint their own shadow inside their rect, so every outer
	// margin gives back what the shadow takes.
	const auto extend = Ui::BoxShadow(st::walletInfoIslandShadow).extend();
	const auto &cardMargin = st::walletSwapCardMargin;
	const auto plateMargin = [&](int top, int bottom) {
		return style::margins(
			cardMargin.left() - extend.left(),
			top - extend.top(),
			cardMargin.right() - extend.right(),
			bottom);
	};

	const auto payCard = container->add(
		object_ptr<SideCard>(container, true),
		plateMargin(cardMargin.top(), 0));
	const auto getCard = container->add(
		object_ptr<SideCard>(container, false),
		plateMargin(st::walletSwapCardsSkip, 0));
	const auto amount = payCard->field();
	payCard->setCaption(L(tr::lng_gram_swap_pay(tr::now), "Отдаёте"));
	getCard->setCaption(
		L(tr::lng_gram_swap_receive(tr::now), "Получаете"));

	const auto flip = Ui::CreateChild<FlipButton>(container.get());
	rpl::combine(
		payCard->geometryValue(),
		getCard->geometryValue()
	) | rpl::on_next([=](QRect payGeometry, QRect getGeometry) {
		const auto seam = (payGeometry.y()
			+ payGeometry.height()
			- extend.bottom()
			+ getGeometry.y()
			+ extend.top()) / 2;
		flip->moveToLeft(
			(container->width() - flip->width()) / 2,
			seam - flip->height() / 2,
			container->width());
		flip->raise();
	}, flip->lifetime());

	// Details: the route and the slippage, nothing else.
	const auto details = container->add(
		object_ptr<DetailsPlate>(container),
		plateMargin(st::walletSwapDetailsSkip, 0));
	const auto rowMargin = style::margins(
		extend.left(),
		0,
		extend.right(),
		0);
	Ui::AddSkip(details, extend.top());
	const auto routeRow = details->add(
		object_ptr<DetailRow>(details, st::walletSwapIconRoute),
		rowMargin);
	const auto venues = details->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			details,
			object_ptr<Ui::VerticalLayout>(details)),
		rowMargin);
	venues->hide(anim::type::instant);
	const auto slipRow = details->add(
		object_ptr<DetailRow>(details, st::walletSwapIconSlippage),
		rowMargin);
	details->separateAbove(slipRow);
	Ui::AddSkip(details, extend.bottom());

	const auto submitWrap = container->add(
		object_ptr<Ui::FixedHeightWidget>(
			container,
			st::walletSendButton.height),
		st::walletSwapButtonMargin);
	const auto submit = Ui::CreateChild<Ui::RoundButton>(
		submitWrap,
		rpl::single(QString()),
		st::walletSendButton);
	submit->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	const auto shine = Ui::CreateChild<SwapShine>(submitWrap);
	submitWrap->widthValue() | rpl::on_next([=](int width) {
		submit->setFullWidth(width);
		submit->moveToLeft(0, 0, width);
		shine->setGeometry(0, 0, width, st::walletSendButton.height);
	}, submit->lifetime());

	const auto routesShown = box->lifetime().make_state<bool>(false);

	const auto balanceText = [=](const TokenView &view, bool link) {
		const auto value = FormatUnits(view.balance, view.decimals)
			+ ' '
			+ view.symbol;
		auto marked = link
			? Ui::Text::Link(value)
			: TextWithEntities{ value };
		return russian
			? TextWithEntities{ u"Баланс: "_q }.append(std::move(marked))
			: tr::lng_gram_swap_balance(
				tr::now,
				lt_amount,
				std::move(marked),
				tr::marked);
	};
	const auto usdText = [=](const BigUint &units, const TokenView &view) {
		if (view.priceUsd <= 0.) {
			return QString();
		}
		const auto usd = units.toDouble()
			/ std::pow(10., view.decimals)
			* view.priceUsd;
		return u"\u2248 $"_q + QString::number(usd, 'f', 2);
	};

	const auto refreshTokens = [=] {
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		payCard->chip()->setToken(
			payToken ? payToken->symbol : QString(),
			payToken ? payToken->image : QImage());
		if (getToken) {
			getCard->chip()->setToken(getToken->symbol, getToken->image);
		} else {
			getCard->chip()->setPlaceholder(L(u"Select"_q, "Выбрать"));
		}
		if (payToken && payToken->balanceKnown) {
			payCard->balance()->setMarkedText(balanceText(*payToken, true));
		} else {
			payCard->balance()->setText(QString());
		}
		if (getToken && getToken->balanceKnown) {
			getCard->balance()->setMarkedText(balanceText(*getToken, false));
		} else {
			getCard->balance()->setText(QString());
		}
		payCard->relayout();
		getCard->relayout();
	};

	const auto swapping = L(u"Swapping…"_q, "Обмениваем…");
	const auto swapped = L(u"Swapped"_q, "Обмен отправлен");
	const auto refreshQuote = [=] {
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		const auto best = state->quotes.empty()
			? nullptr
			: &state->quotes.front();

		// Amounts and their dollar value.
		if (getToken && best) {
			getCard->setAmount(
				u"\u2248 "_q + FormatUnits(best->ask, getToken->decimals),
				false);
		} else {
			getCard->setAmount(u"0"_q, true);
		}
		payCard->setValue(
			(payToken && state->offerValid)
				? usdText(state->offer, *payToken)
				: QString(),
			QString(),
			false);
		const auto impact = best ? (best->priceImpact * 100.) : 0.;
		const auto impactText = (impact > 1.)
			? (russian
				? (u"влияние на цену \u2212"_q
					+ QString::number(impact, 'f', 1) + '%')
				: tr::lng_gram_swap_impact(
					tr::now,
					lt_percent,
					u"\u2212"_q + QString::number(impact, 'f', 1) + '%'))
			: QString();
		getCard->setValue(
			(getToken && best) ? usdText(best->ask, *getToken) : QString(),
			impactText,
			impact > 1.);

		// Route and the venues that lost to it.
		const auto routeLabel = L(tr::lng_gram_swap_route(tr::now), "Маршрут");
		if (best && Swap::IsCurveVenue(best->venue)) {
			const auto curveToken = (payToken && payToken->bonding)
				? payToken
				: getToken;
			const auto pad = (curveToken && !curveToken->pad.isEmpty())
				? Tokens::PadDisplayName(curveToken->pad)
				: Swap::VenueName(best->venue);
			routeRow->setText(
				routeLabel,
				pad,
				L(u"curve"_q, "кривая"));
		} else if (best) {
			routeRow->setText(
				routeLabel,
				Swap::VenueName(best->venue),
				L(tr::lng_gram_swap_best(tr::now), "лучший"));
		} else {
			routeRow->setText(routeLabel, u"\u2014"_q);
		}
		const auto inner = venues->entity();
		if (state->routesDirty) {
			state->routesDirty = false;
			while (inner->count()) {
				delete inner->widgetAt(0);
			}
			if (best && getToken) {
				for (auto i = 1; i < int(state->quotes.size()); ++i) {
					const auto &other = state->quotes[i];
					inner->add(object_ptr<VenueRow>(
						inner,
						Swap::VenueName(other.venue),
						FormatUnits(other.ask, getToken->decimals)
							+ ' '
							+ getToken->symbol));
				}
				if (state->quotes.size() > 1) {
					Ui::AddSkip(inner, st::walletSwapCardsSkip / 2);
				}
			}
			inner->resizeToWidth(details->width()
				- extend.left()
				- extend.right());
		}
		const auto expandable = best && (state->quotes.size() > 1);
		if (!expandable) {
			*routesShown = false;
		}
		venues->toggle(*routesShown, anim::type::normal);
		routeRow->setChevronAngle(*routesShown ? 90. : 0.);

		const auto slippage = QString::number(state->slippageBps / 100.)
			+ '%';
		slipRow->setText(
			L(tr::lng_gram_swap_slippage(tr::now), "Проскальзывание"),
			slippage);

		// Everything the user has to do next lives in the one button.
		auto text = QString();
		auto enabled = false;
		if (state->submitted) {
			text = swapped;
		} else if (state->sending) {
			text = swapping;
		} else if (state->retry) {
			text = L(tr::lng_gram_swap_refresh(tr::now), "Обновить курс");
			enabled = true;
		} else if (!getToken) {
			text = L(tr::lng_gram_swap_choose(tr::now), "Выберите токен");
		} else if (!state->offerValid) {
			text = L(tr::lng_gram_swap_enter(tr::now), "Введите сумму");
		} else if (state->building) {
			text = L(u"Estimating fee…"_q, "Считаем комиссию…");
		} else if (state->quoting) {
			text = L(
				tr::lng_gram_swap_quoting(tr::now),
				"Ищем лучший курс\xe2\x80\xa6");
		} else if (payToken
			&& payToken->balanceKnown
			&& payToken->balance < state->offer) {
			text = russian
				? (u"Недостаточно "_q + payToken->symbol)
				: tr::lng_gram_swap_insufficient(
					tr::now,
					lt_symbol,
					payToken->symbol);
		} else if (!best) {
			const auto curveToken = (payToken && payToken->bonding)
				? payToken
				: (getToken && getToken->bonding)
				? getToken
				: nullptr;
			if (curveToken) {
				const auto pad = Tokens::PadDisplayName(curveToken->pad);
				text = russian
					? (u"Торгуется на "_q
						+ pad
						+ u" — обмен после миграции"_q)
					: (u"Trades on "_q
						+ pad
						+ u" — swap after migration"_q);
			} else {
				text = L(
					tr::lng_gram_swap_no_route(tr::now),
					"Нет пула для этой пары");
			}
		} else {
			text = L(tr::lng_gram_swap_button(tr::now), "Обменять");
			enabled = (state->prepared != nullptr);
		}
		submit->setText(rpl::single(text));
		SetDisabledLook(submit, !enabled);
	};

	const auto invalidate = [=] {
		++state->revision;
		state->quoteTimer.cancel();
		state->expire.cancel();
		state->routesDirty = !state->quotes.empty() || state->routesDirty;
		session->wallet().cancelFeeEstimate(state->previewOwner);
		state->prepared.reset();
		state->building = state->retry = false;
		state->review.clear();
		state->quotes.clear();
	};
	const auto failed = [=](QString error) {
		state->expire.cancel();
		state->prepared.reset();
		state->building = false;
		state->retry = true;
		state->review.clear();
		refreshQuote();
		show->showToast(error.isEmpty()
			? tr::lng_gram_swap_failed(tr::now)
			: error);
	};
	state->expire.setCallback([=] {
		if (!state->sending) {
			invalidate();
			failed(SendErrorText(SendError::QuoteExpired, TransferMinNanos(session)));
		}
	});
	const auto prepare = [=] {
		const auto revision = state->revision;
		const auto owner = session->wallet().addressFriendly(true);
		const auto getToken = token(state->get);
		if (!getToken || owner.isEmpty()) {
			failed(tr::lng_gram_swap_not_ready(tr::now));
			return;
		}
		const auto decimals = getToken->decimals;
		const auto symbol = getToken->symbol;
		const auto invalid = [=] {
			return revision != state->revision;
		};
		const auto fail = crl::guard(box, [=](QString) {
			if (!invalid()) {
				failed(QString());
			}
		});
		state->owner = owner;
		state->building = true;
		refreshQuote();
		state->router.build(
			state->pay,
			state->get,
			state->quotes.front(),
			state->slippageBps,
			crl::guard(box, [=](Swap::BuiltSwap built) {
				if (invalid()) {
					return;
				}
				state->operationId = QUuid::createUuid().toString(
					QUuid::WithoutBraces).toStdString();
				const auto transfer = BuildTransfer(built.messages, state->operationId);
				if (!transfer || transfer->totalNano <= 0
					|| transfer->messages.size() != 1 || built.minAsk.isZero()
					|| owner != session->wallet().addressFriendly(true)) {
					failed(QString());
					return;
				}
				const auto minimum = QString::fromStdString(
					built.minAsk.toAmount(decimals, decimals)) + ' ' + symbol;
				session->wallet().estimateTonConnect(
					state->previewOwner,
					transfer,
					crl::guard(box, [=](FeeResult result) {
						if (invalid()) {
							return;
						}
						if (result.error != SendError::None || !result.prepared
							|| result.feeNano < 0) {
							failed(SendErrorText(result.error, TransferMinNanos(session)));
							return;
						}
						const auto fee = BigUint(uint64_t(result.feeNano));
						const auto total = BigUint(uint64_t(transfer->totalNano)).add(fee);
						const auto gram = [](const BigUint &value) {
							return QString::fromStdString(value.toAmount(9, 9)) + u" GRAM"_q;
						};
						state->review = L(u"Minimum: "_q, "Минимум: ") + minimum
							+ L(u"\nNetwork fee ≈ "_q, "\nКомиссия сети ≈ ") + gram(fee)
							+ L(u"\nTotal GRAM incl. gas ≈ "_q, "\nС газом и комиссией ≈ ") + gram(total)
							+ u"\n"_q + transfer->messages.front().destination;
						state->prepared = std::move(result.prepared);
						state->building = false;
						refreshQuote();
					}));
			}),
			fail);
	};
	const auto requestQuote = [=] {
		if (state->sending) {
			return;
		}
		invalidate();
		const auto revision = state->revision;
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		const auto parsed = (payToken && payToken->metaKnown)
			? BigUint::FromAmount(
				amount->getLastText().toStdString(),
				payToken->decimals)
			: std::nullopt;
		state->offerValid = parsed && !parsed->isZero();
		state->offer = state->offerValid ? *parsed : BigUint();
		if (!state->offerValid || !getToken || !getToken->metaKnown) {
			state->quoting = false;
			refreshQuote();
			return;
		}
		state->quoting = true;
		refreshQuote();
		state->quotedAt = crl::now();
		state->router.quote(
			state->pay,
			state->get,
			state->offer,
			state->slippageBps,
			crl::guard(box, [=](std::vector<Quote> quotes) {
				if (revision != state->revision) {
					return;
				}
				state->quoting = false;
				state->quotes = std::move(quotes);
				state->routesDirty = true;
				if (state->quotes.empty()) {
					refreshQuote();
				} else {
					const auto left = kQuoteLifetime - (crl::now() - state->quotedAt);
					if (left <= 0) {
						failed(SendErrorText(SendError::QuoteExpired, TransferMinNanos(session)));
						return;
					}
					state->expire.callOnce(left);
					prepare();
				}
			}));
	};
	state->quoteTimer.setCallback(requestQuote);
	const auto scheduleQuote = [=] {
		if (state->sending) {
			return;
		}
		invalidate();
		state->quoting = true;
		const auto payToken = token(state->pay);
		const auto parsed = (payToken && payToken->metaKnown)
			? BigUint::FromAmount(
				amount->getLastText().toStdString(),
				payToken->decimals)
			: std::nullopt;
		state->offerValid = parsed && !parsed->isZero();
		refreshQuote();
		if (state->offerValid) {
			state->quoteTimer.callOnce(kQuoteDelay);
		} else {
			state->quoting = false;
		}
	};

	// Digits and one decimal separator only, a comma typed as a dot.
	amount->changes() | rpl::on_next([=] {
		const auto text = amount->getLastText();
		auto clean = QString();
		auto dot = false;
		for (const auto ch : text) {
			if (ch.isDigit()) {
				clean.append(ch);
			} else if ((ch == '.' || ch == ',') && !dot) {
				dot = true;
				clean.append(clean.isEmpty() ? u"0."_q : u"."_q);
			}
		}
		if (clean != text) {
			amount->setText(clean);
			amount->setCursorPosition(clean.size());
			return;
		}
		scheduleQuote();
	}, amount->lifetime());

	state->tokensChanged.events() | rpl::on_next([=] {
		if (state->sending) {
			return;
		}
		refreshTokens();
		if (state->quotes.empty() && !state->quoting && !state->retry) {
			requestQuote();
		} else {
			refreshQuote();
		}
	}, box->lifetime());

	payCard->balance()->overrideLinkClickHandler([=] {
		const auto payToken = token(state->pay);
		if (!payToken || !payToken->balanceKnown) {
			return;
		}
		auto max = payToken->balance;
		if (IsGram(state->pay)) {
			// Keep enough for the gas the swap attaches.
			const auto reserve = BigUint(uint64_t(350'000'000));
			max = (reserve < max) ? max.sub(reserve) : BigUint();
		}
		amount->setText(QString::fromStdString(
			max.toAmount(payToken->decimals, payToken->decimals)));
	});

	const auto choose = [=](bool payingSide) {
		ShowTokenPicker(show, state, guard, [=](QString master) {
			auto &mine = payingSide ? state->pay : state->get;
			auto &other = payingSide ? state->get : state->pay;
			if (master == other) {
				std::swap(state->pay, state->get);
			} else {
				mine = master;
			}
			LoadToken(session, state, master, guard);
			refreshTokens();
			scheduleQuote();
		});
	};
	payCard->chip()->setClickedCallback([=] { choose(true); });
	getCard->chip()->setClickedCallback([=] { choose(false); });
	flip->setClickedCallback([=] {
		if (state->get.isEmpty()) {
			return;
		}
		flip->turn();
		std::swap(state->pay, state->get);
		const auto best = state->quotes.empty()
			? std::optional<BigUint>()
			: std::make_optional(state->quotes.front().ask);
		const auto payToken = token(state->pay);
		if (best && payToken) {
			amount->setText(QString::fromStdString(
				best->toAmount(payToken->decimals, payToken->decimals)));
		}
		refreshTokens();
		scheduleQuote();
	});

	routeRow->setClickedCallback([=] {
		if (state->quotes.size() < 2) {
			return;
		}
		*routesShown = !*routesShown;
		venues->toggle(*routesShown, anim::type::normal);
		routeRow->setChevronAngle(*routesShown ? 90. : 0.);
	});

	// Native Telegram menus: icons on the left with their own column,
	// anchored under the control (top-right corner) so they stay inside.
	const auto popupUnder = [=](not_null<QWidget*> anchor, int rightInset) {
		state->menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
		const auto scope = WindowPaletteScope(state->menu.get());
		state->menu->popup(anchor->mapToGlobal(QPoint(
			anchor->width() - rightInset,
			anchor->height())));
	};
	const auto showSlippageMenu = [=](
			not_null<QWidget*> anchor,
			int rightInset) {
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			anchor,
			st::popupMenuWithIcons);
		for (const auto bps : { 50, 100, 300, 500 }) {
			state->menu->addAction(
				QString::number(bps / 100.) + '%',
				[=] {
					state->slippageBps = bps;
					requestQuote();
				},
				(bps == state->slippageBps) ? &st::menuIconSelect : nullptr);
		}
		popupUnder(anchor, rightInset);
	};
	slipRow->setClickedCallback([=] {
		showSlippageMenu(slipRow, st::walletSwapRowRight);
	});

	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	const auto more = box->addTopButton(st::boxTitleMenu, nullptr);
	more->setClickedCallback([=] {
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			more,
			st::popupMenuWithIcons);
		state->menu->addAction(
			L(tr::lng_gram_swap_slippage(tr::now), "Проскальзывание")
				+ u": "_q
				+ QString::number(state->slippageBps / 100.)
				+ '%',
			[=] {
				crl::on_main(box, [=] { showSlippageMenu(more, 0); });
			},
			&st::menuIconSettings);
		if (state->prepared && !state->review.isEmpty()) {
			const auto title = L(u"Swap details"_q, "Детали обмена");
			state->menu->addAction(title, [=] {
				if (!state->prepared || state->review.isEmpty()) {
					return;
				}
				const auto summary = state->review;
				show->showBox(Box([=](not_null<Ui::GenericBox*> info) {
					info->setStyle(st::walletDetailsBox);
					info->setWidth(st::boxWideWidth);
					info->setTitle(rpl::single(title));
					info->addRow(object_ptr<Ui::FlatLabel>(
						info, summary, st::walletRowDateLabel), st::boxRowPadding);
					info->addButton(tr::lng_close(), [=] { info->closeBox(); });
				}));
			}, &st::menuIconInfo);
		}
		state->menu->addAction(
			L(tr::lng_gram_swap_refresh(tr::now), "Обновить курс"),
			[=] { requestQuote(); },
			&st::menuIconRestore);
		popupUnder(more, 0);
	});

	const auto busy = [=](bool sending) {
		state->sending = sending;
		flip->setSwapping(sending);
		if (sending) {
			shine->start(swapping);
		} else {
			shine->stop();
		}
		container->QWidget::setEnabled(!sending);
		more->QWidget::setEnabled(!sending);
		refreshQuote();
	};
	const auto fresh = [=] {
		return state->prepared
			&& state->owner == session->wallet().addressFriendly(true)
			&& crl::now() - state->quotedAt < kQuoteLifetime;
	};
	submit->setClickedCallback([=] {
		if (state->sending || state->building || state->quoting) {
			return;
		}
		if (state->retry || !fresh()) {
			requestQuote();
			return;
		}
		if (session->wallet().presenceCurrent() != Presence::Ready) {
			show->showToast(tr::lng_gram_swap_not_ready(tr::now));
			return;
		}
		const auto payToken = token(state->pay);
		const auto parsed = payToken
			? BigUint::FromAmount(
				amount->getLastText().toStdString(),
				payToken->decimals)
			: std::nullopt;
		if (!parsed || !(*parsed == state->offer) || state->quotes.empty()
			|| (payToken->balanceKnown && payToken->balance < state->offer)) {
			requestQuote();
			return;
		}
		const auto receive = token(state->get);
		if (!receive || !receive->metaKnown) {
			requestQuote();
			return;
		}
		const auto expected = u"≈ +"_q
			+ FormatUnits(state->quotes.front().ask, receive->decimals)
			+ ' ' + receive->symbol;
		const auto image = receive->image;
		busy(true);
		AcquireWalletKey(
			show,
			[=] { return guard != nullptr; },
			state->keyLifetime,
			crl::guard(box, [=](KeyAuthorization auth) {
				if (!auth.grant) {
					busy(false);
					if (!fresh()) {
						requestQuote();
					}
					return;
				}
				auto &wallet = session->wallet();
				const auto refusal = fresh()
					? wallet.sendRefusal(state->prepared, auth)
					: SendError::QuoteExpired;
				if (refusal != SendError::None) {
					busy(false);
					failed(SendErrorText(refusal, TransferMinNanos(session)));
					return;
				}
				wallet.sendTonConnect(
					std::move(auth),
					state->prepared,
					TonConnectSendLink{
						.operationId = state->operationId,
						.handoff = [](const QString &) { return true; },
					},
					crl::guard(box, [=](TonConnectSendResult result) {
						if (result.error == SendError::None
							&& !result.signedBoc.isEmpty()) {
							const auto remaining = shine->remainingTurn();
							base::call_delayed(remaining, box, [=] {
								state->submitted = true;
								flip->setSwapping(false);
								shine->start(swapped, expected, image);
								refreshQuote();
								base::call_delayed(kSwapFinish, box, [=] {
									show->showToast(tr::lng_gram_swap_sent(tr::now));
									box->closeBox();
								});
							});
							return;
						}
						busy(false);
						failed(SendErrorText(result.error, TransferMinNanos(session)));
					}),
					[=](SendError error) {
						if (error == SendError::KeyChanged && show->valid()) {
							ShowWalletKeyChanged(show);
						}
					});
			}));
	});

	refreshTokens();
	refreshQuote();
	box->setFocusCallback([=] { amount->setFocusFast(); });
}

} // namespace

void ShowJettonTransfer(
		std::shared_ptr<Main::SessionShow> show,
		Tokens::TokenBalance balance) {
	const auto session = &show->session();
	const auto owner = Gram::CellKit::ParseAddress(balance.ownerAddress.toStdString());
	const auto wallet = Gram::CellKit::ParseAddress(balance.walletAddress.toStdString());
	const auto available = BigUint::FromDecimal(balance.balanceUnits.toStdString());
	const auto decimals = balance.meta.decimals;
	const auto error = L(tr::lng_gram_transfer_error(tr::now),
		"Проверьте кошелёк, баланс токена и GRAM для комиссии.");
	if (!owner || !wallet || !available || available->isZero()
		|| decimals < 0 || decimals > 30
		|| session->wallet().addressFriendly(true) != balance.ownerAddress) {
		show->showToast(error);
		return;
	}
	auto symbol = balance.meta.symbol.left(16);
	symbol.remove(QRegularExpression(u"[^A-Za-z0-9._-]"_q));
	if (symbol.isEmpty()) {
		symbol = balance.meta.master.left(8);
	}
	const auto review = L(tr::lng_gram_transfer_review(tr::now), "Проверить перевод");
	const auto gas = L(tr::lng_gram_transfer_gas(tr::now),
		"На газ выделяется 0,1 GRAM. Взимается комиссия сети. Без комментария.");
	const auto destination = L(tr::lng_gram_transfer_address(tr::now),
		"TON-адрес получателя");
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setStyle(st::walletDetailsBox);
		box->setWidth(st::boxWideWidth);
		box->setTitle(rpl::single(L(tr::lng_gram_tokens_send(tr::now),
			"Отправить") + u" "_q + symbol));
		box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
		const auto field = [=](QString hint) {
			return box->addRow(object_ptr<Ui::InputField>(
				box,
				st::walletSwapSearchField,
				rpl::single(std::move(hint))),
				st::walletSwapSearchMargin);
		};
		const auto address = field(destination);
		const auto card = box->addRow(
			object_ptr<SideCard>(box, true), st::walletSwapCardMargin);
		const auto amount = card->field();
		card->setCaption(L(tr::lng_gram_transfer_amount(tr::now), "Сумма"));
		card->chip()->setToken(symbol, QImage());
		Tokens::RequestTokenImage(session, balance.meta.master,
			st::walletSwapChipLogo, crl::guard(box, [=](QImage image) {
				card->chip()->setToken(symbol, image);
			}));
		const auto maximum = QString::fromStdString(available->toAmount(decimals, decimals));
		card->balance()->setMarkedText(Ui::Text::Link(maximum + u" "_q + symbol));
		card->balance()->overrideLinkClickHandler([=] {
			amount->setText(maximum);
			amount->setFocusFast();
		});
		card->relayout();
		box->addRow(object_ptr<Ui::FlatLabel>(box, gas, st::walletRowDateLabel),
			st::boxRowPadding);
		box->setFocusCallback([=] { address->setFocusFast(); });
		box->addButton(rpl::single(review), [=] {
			const auto text = address->getLastText().trimmed();
			const auto recipient = Gram::CellKit::ParseAddress(text.toStdString());
			if (!recipient || recipient->workchain != 0
				|| (text != QString::fromStdString(Gram::CellKit::FormatAddress(*recipient, true))
					&& text != QString::fromStdString(Gram::CellKit::FormatAddress(*recipient, false)))
				|| *recipient == Gram::CellKit::Address()
				|| *recipient == *wallet
				|| Tokens::NormalizeAddress(text) == balance.meta.master) {
				address->showError();
				return;
			}
			const auto input = amount->getLastText().trimmed();
			static const auto pattern = QRegularExpression(
				u"^[0-9]{1,37}([.,][0-9]{1,30})?$"_q);
			if (!pattern.match(input).hasMatch()) {
				amount->showError();
				return;
			}
			const auto units = BigUint::FromAmount(input.toStdString(), decimals);
			if (!units || units->isZero() || units->bitLength() > 120
				|| *available < *units) {
				amount->showError();
				return;
			}
			const auto message = SwapPayloads::Transfer(
				*wallet, *owner, *recipient, *units,
				QRandomGenerator::system()->generate64());
			if (session->wallet().addressFriendly(true) != balance.ownerAddress
				|| session->wallet().balanceNano() <= 100'000'000) {
				show->showToast(error);
				return;
			}
			const auto exact = QString::fromStdString(units->toAmount(decimals, decimals))
				+ u" "_q + symbol;
			const auto weak = QPointer<Ui::GenericBox>(box.get());
			show->showBox(Box([=](not_null<Ui::GenericBox*> check) {
				check->setStyle(st::walletDetailsBox);
				check->setWidth(st::boxWideWidth);
				check->setTitle(rpl::single(review));
				const auto summary = exact + u"\n"_q + balance.meta.master
					+ u"\n\n"_q + destination + u"\n"_q + text
					+ u"\n\n"_q + gas;
				check->addRow(object_ptr<Ui::FlatLabel>(
					check, summary, st::walletRowDateLabel), st::boxRowPadding);
				check->addButton(tr::lng_continue(), [=] {
					const auto guard = QPointer<Ui::GenericBox>(check.get());
					ShowTransactionConfirm(show, { message }, exact, text,
						balance.ownerAddress, [=] {
							if (guard) {
								guard->closeBox();
							}
							if (weak) {
								weak->closeBox();
							}
						});
				});
				check->addTopButton(st::boxTitleClose, [=] { check->closeBox(); });
			}));
		});
	}));
}

std::shared_ptr<const TonConnectTransfer> BuildUsdtTransfer(
	const Tokens::TokenBalance &balance,
	const QString &address,
	int64 units,
	uint64 queryId,
	const std::string &operationId) {
	const auto owner = Gram::CellKit::ParseAddress(balance.ownerAddress.toStdString());
	const auto wallet = Gram::CellKit::ParseAddress(balance.walletAddress.toStdString());
	const auto recipient = Gram::CellKit::ParseAddress(address.toStdString());
	if (!owner || !wallet || !recipient || recipient->workchain != 0
		|| *recipient == Gram::CellKit::Address() || *recipient == *owner
		|| *recipient == *wallet || Tokens::NormalizeAddress(address) == balance.meta.master
		|| (address != QString::fromStdString(Gram::CellKit::FormatAddress(*recipient, true))
			&& address != QString::fromStdString(Gram::CellKit::FormatAddress(*recipient, false)))
		|| balance.meta.master != QString::fromLatin1(Tokens::kUsdtMaster)
		|| balance.meta.decimals != 6 || units <= 0
		|| units > balance.balanceUnits.toLongLong()) {
		return nullptr;
	}
	return BuildTransfer({ SwapPayloads::Transfer(
		*wallet, *owner, *recipient, BigUint(uint64_t(units)), queryId) }, operationId);
}

void ShowSwapBox(
		std::shared_ptr<Main::SessionShow> show,
		const QString &pay,
		const QString &get) {
	show->showBox(Box(SwapBox, show, pay, get));
}

namespace Tokens {

void OpenSwap(
		not_null<Window::SessionController*> controller,
		const QString &payMaster,
		const QString &getMaster) {
	ShowSwapBox(TonConnectBoxShow(controller), payMaster, getMaster);
}

} // namespace Tokens
} // namespace Wallet
