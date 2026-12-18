/*
 * MixerChannelView.h - the mixer channel view
 *
 * Copyright (c) 2022 saker <sakertooth@gmail.com>
 *
 * This file is part of MXM (Musica ex Machina), a fork of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "MixerChannelView.h"

#include <QActionGroup>
#include <QCheckBox>
#include <QFont>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "AudioEngine.h"
#include "AutomatableButton.h"
#include "CaptionMenu.h"
#include "ColorChooser.h"
#include "ConfigManager.h"
#include "EffectRackView.h"
#include "Fader.h"
#include "GuiApplication.h"
#include "Knob.h"
#include "LcdWidget.h"
#include "mxm_math.h"
#include "Mixer.h"
#include "MixerView.h"
#include "PeakIndicator.h"
#include "PluginBusRoutingView.h"
#include "SendButtonIndicator.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui {

namespace {

//! Crisp procedural vector indicator for mixer send/receive routing arrows.
class RouteArrowWidget final : public QWidget
{
public:
	enum class Kind { ReceiveBadge, SendFlow };

	explicit RouteArrowWidget(Kind kind, QWidget* parent = nullptr)
		: QWidget(parent)
		, m_kind(kind)
	{
		setFixedSize(kind == Kind::ReceiveBadge ? QSize(56, 20) : QSize(28, 10));
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);

		if (m_kind == Kind::ReceiveBadge)
		{
			const QRectF r = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
			const QPainterPath pill = theme::chamferedRectPath(r, 3.0);
			const QColor accent = theme::bebopAmber();
			p.setBrush(theme::withAlpha(accent, 48));
			p.setPen(Qt::NoPen);
			p.drawPath(pill);
			theme::drawNeonPath(p, pill, accent, 1.0, 1.15);

			p.setFont(theme::microLegendFont(font(), 9, true));
			p.setPen(accent.lighter(120));
			p.drawText(r.adjusted(4.0, 0.0, -13.0, 0.0), Qt::AlignCenter, tr("RECV"));

			const qreal ax = r.right() - 7.5;
			const qreal ay = r.center().y();
			const QPointF chevron[3] = {
				QPointF(ax - 2.8, ay - 1.6),
				QPointF(ax, ay + 2.0),
				QPointF(ax + 2.8, ay - 1.6)
			};
			p.setPen(QPen(accent.lighter(120), 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawPolyline(chevron, 3);
		}
		else
		{
			const qreal cx = width() * 0.5;
			const qreal cy = height() * 0.5;
			const QPointF chevron[3] = {
				QPointF(cx - 5.0, cy - 2.2),
				QPointF(cx, cy + 2.6),
				QPointF(cx + 5.0, cy - 2.2)
			};
			theme::drawNeonPolyline(p, chevron, 3, theme::neonCyan(), 1.4, 1.25);
		}
	}

private:
	Kind m_kind;
};

QString cssColor(const QColor& color)
{
	return color.alpha() == 255
		? color.name(QColor::HexRgb)
		: QStringLiteral("rgba(%1, %2, %3, %4)")
			.arg(color.red()).arg(color.green()).arg(color.blue()).arg(color.alpha());
}

QString toolButtonStyle(const QColor& bg, const QColor& fg, const QColor& border,
	const QColor& hoverBg, int fontSize, int padding,
	const QColor& hoverFg = {}, const QColor& hoverBorder = {})
{
	QString hover = QStringLiteral("background: %1;").arg(cssColor(hoverBg));
	if (hoverFg.isValid()) { hover += QStringLiteral(" color: %1;").arg(cssColor(hoverFg)); }
	if (hoverBorder.isValid()) { hover += QStringLiteral(" border-color: %1;").arg(cssColor(hoverBorder)); }
	return QStringLiteral(
		"QToolButton { background: %1; color: %2; border: 1px solid %3;"
		" border-radius: 3px; font-size: %4px; font-weight: bold; padding: 0px %5px; }"
		"QToolButton:hover { %6 }")
		.arg(cssColor(bg), cssColor(fg), cssColor(border))
		.arg(fontSize).arg(padding).arg(hover);
}

const QString kBadgeSurroundStyle = toolButtonStyle(
	theme::withAlpha(theme::phosphorGreen(), 30), theme::phosphorGreen(),
	theme::phosphorGreen(), theme::withAlpha(theme::phosphorGreen(), 50), 10, 6);
const QString kBadgeMonoStyle = toolButtonStyle(
	theme::recessedBg(), theme::textSecondary(), theme::hairlineBright(),
	theme::hoverBg(), 10, 6);
const QString kBadgeStereoStyle = toolButtonStyle(
	theme::recessedBg(), theme::textPrimary(), theme::hairlineBright(),
	theme::hoverBg(), 10, 6, theme::textPrimary(), theme::neonCyan());
const QString kHrtfOnStyle = toolButtonStyle(
	theme::withAlpha(theme::phosphorGreen(), 30), theme::phosphorGreen(),
	theme::phosphorGreen(), theme::withAlpha(theme::phosphorGreen(), 50), 9, 5);
const QString kHrtfOffStyle = toolButtonStyle(
	theme::recessedBg(), theme::textPrimary(), theme::hairlineBright(),
	theme::hoverBg(), 9, 5, theme::textPrimary(), theme::neonCyan());

} // namespace

MixerChannelView::MixerChannelView(QWidget* parent, MixerView* mixerView, int channelIndex)
	: QWidget(parent)
	, m_mixerView(mixerView)
	, m_channelIndex(channelIndex)
{
	auto receiveArrowContainer = new QWidget{};
	auto receiveArrowLayout = new QVBoxLayout{receiveArrowContainer};
	m_receiveArrow = new RouteArrowWidget{RouteArrowWidget::Kind::ReceiveBadge, receiveArrowContainer};
	receiveArrowLayout->setContentsMargins(0, 0, 0, 0);
	receiveArrowLayout->setSpacing(0);
	receiveArrowLayout->addWidget(m_receiveArrow, 0, Qt::AlignHCenter);

	auto sendButtonContainer = new QWidget{};
	auto sendButtonLayout = new QVBoxLayout{sendButtonContainer};
	m_sendButton = new SendButtonIndicator{this, this, mixerView};
	sendButtonLayout->setContentsMargins(0, 0, 0, 0);
	sendButtonLayout->setSpacing(0);
	sendButtonLayout->addWidget(m_sendButton, 0, Qt::AlignHCenter);

	m_receiveArrowOrSendButton = new QStackedWidget{this};
	m_receiveArrowOrSendButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	m_receiveArrowStackedIndex = m_receiveArrowOrSendButton->addWidget(receiveArrowContainer);
	m_sendButtonStackedIndex = m_receiveArrowOrSendButton->addWidget(sendButtonContainer);

	m_sendKnob = new Knob{KnobType::Bright26, this, tr("Channel send amount")};
	m_sendKnob->hide();

	m_sendArrow = new RouteArrowWidget{RouteArrowWidget::Kind::SendFlow, this};
	m_sendArrow->hide();

	m_channelNumberLcd = new LcdWidget{2, this};
	m_channelNumberLcd->setValue(channelIndex);

	const auto mixerChannel = Engine::mixer()->mixerChannel(channelIndex);
	const auto mixerName = mixerChannel->m_name;
	connect(&mixerChannel->m_channelLayoutModel, &ComboBoxModel::dataChanged,
		this, &MixerChannelView::updateChannelLayoutUi);

	m_renameLineEdit = new QLineEdit{mixerName, this};
	m_renameLineEdit->setAlignment(Qt::AlignCenter);
	QFont nameFont = font();
	nameFont.setPixelSize(12);
	nameFont.setWeight(QFont::DemiBold);
	m_renameLineEdit->setFont(nameFont);
	m_renameLineEdit->setFixedWidth(68);
	m_renameLineEdit->setFixedHeight(20);
	m_renameLineEdit->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	m_renameLineEdit->setReadOnly(true);
	m_renameLineEdit->setAttribute(Qt::WA_TransparentForMouseEvents, true);
	m_renameLineEdit->installEventFilter(this);

	m_muteButton = new AutomatableButton(this, tr("Mute"));
	m_muteButton->setObjectName("btn-mute");
	m_muteButton->setToolTip(tr("Mute this channel"));
	m_muteButton->setCheckable(true);
	m_muteButton->setModel(&mixerChannel->m_muteModel);

	m_soloButton = new AutomatableButton(this, tr("Solo"));
	m_soloButton->setObjectName("btn-solo");
	m_soloButton->setToolTip(tr("Solo this channel"));
	m_soloButton->setCheckable(true);
	m_soloButton->setModel(&mixerChannel->m_soloModel);

	auto soloMuteLayout = new QHBoxLayout();
	soloMuteLayout->setContentsMargins(0, 1, 0, 1);
	soloMuteLayout->setSpacing(6);
	soloMuteLayout->addStretch();
	soloMuteLayout->addWidget(m_soloButton);
	soloMuteLayout->addWidget(m_muteButton);
	soloMuteLayout->addStretch();

	m_layoutBadge = new QToolButton(this);
	m_layoutBadge->setCursor(Qt::PointingHandCursor);
	m_layoutBadge->setAutoRaise(false);
	m_layoutBadge->setFixedHeight(18);
	m_layoutBadge->setFocusPolicy(Qt::NoFocus);
	connect(m_layoutBadge, &QToolButton::clicked, this, &MixerChannelView::openChannelLayoutMenu);

	if (isMasterChannel())
	{
		m_hrtfButton = new QToolButton(this);
		m_hrtfButton->setCheckable(true);
		m_hrtfButton->setCursor(Qt::PointingHandCursor);
		m_hrtfButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
		m_hrtfButton->setIcon(embed::getIconPixmap("headphones"));
		m_hrtfButton->setIconSize(QSize(11, 11));
		m_hrtfButton->setText(tr("HRTF"));
		m_hrtfButton->setFixedHeight(18);
		m_hrtfButton->setFocusPolicy(Qt::NoFocus);
		if (auto* engine = Engine::audioEngine())
		{
			m_hrtfButton->setChecked(engine->hrtfEnabled());
			connect(m_hrtfButton, &QToolButton::toggled, this, [engine](bool checked) {
				engine->setHrtfEnabled(checked);
			});
			connect(engine, &AudioEngine::hrtfChanged, this, &MixerChannelView::updateHrtfUi);
		}
	}

	m_fader = new Fader{&mixerChannel->m_volumeModel, tr("Fader %1").arg(channelIndex), this};

	m_peakIndicator = new PeakIndicator(this);
	connect(m_fader, &Fader::peakChanged, m_peakIndicator, &PeakIndicator::updatePeak);

	m_effectRackView = new EffectRackView{&mixerChannel->m_fxChain, mixerView->m_racksWidget};
	m_effectRackView->setFixedWidth(EffectRackView::DEFAULT_WIDTH);

	auto mainLayout = new QVBoxLayout{this};
	mainLayout->setContentsMargins(5, 6, 5, 6);
	mainLayout->setSpacing(4);

	mainLayout->addWidget(m_receiveArrowOrSendButton, 0, Qt::AlignHCenter);
	mainLayout->addWidget(m_sendKnob, 0, Qt::AlignHCenter);
	mainLayout->addWidget(m_sendArrow, 0, Qt::AlignHCenter);
	mainLayout->addWidget(m_channelNumberLcd, 0, Qt::AlignHCenter);
	mainLayout->addWidget(m_renameLineEdit, 0, Qt::AlignHCenter);
	mainLayout->addLayout(soloMuteLayout);
	mainLayout->addWidget(m_layoutBadge, 0, Qt::AlignHCenter);
	if (m_hrtfButton) { mainLayout->addWidget(m_hrtfButton, 0, Qt::AlignHCenter); }
	mainLayout->addWidget(m_peakIndicator);
	mainLayout->addWidget(m_fader, 1, Qt::AlignHCenter);

	updateChannelLayoutUi();

	connect(m_renameLineEdit, &QLineEdit::editingFinished, this, &MixerChannelView::renameFinished);

	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
	setFocusPolicy(Qt::StrongFocus);
}

void MixerChannelView::contextMenuEvent(QContextMenuEvent*)
{
	auto contextMenu = new CaptionMenu(mixerChannel()->m_name, this);

	if (!isMasterChannel()) // no move-options in master
	{
		contextMenu->addAction(tr("Move &left"), this, &MixerChannelView::moveChannelLeft);
		contextMenu->addAction(tr("Move &right"), this, &MixerChannelView::moveChannelRight);
	}

	contextMenu->addAction(tr("Rename &channel"), this, &MixerChannelView::renameChannel);

	auto layoutMenu = QMenu{tr("Channel layout"), this};
	layoutMenu.setIcon(embed::getIconPixmap("setup_audio"));
	populateChannelLayoutMenu(layoutMenu);
	contextMenu->addMenu(&layoutMenu);

	if (isMasterChannel())
	{
		if (auto* engine = Engine::audioEngine())
		{
			auto* hrtfAction = contextMenu->addAction(
				embed::getIconPixmap("headphones"),
				tr("HRTF binaural headphone monitoring"));
			hrtfAction->setCheckable(true);
			hrtfAction->setChecked(engine->hrtfEnabled());
			connect(hrtfAction, &QAction::toggled, this, [engine](bool checked) {
				engine->setHrtfEnabled(checked);
			});
		}
	}

	if (!isMasterChannel())
	{
		auto sendsMenu = QMenu{tr("Sends"), this};
		sendsMenu.setToolTipsVisible(true);
		for (int i = 0; i < static_cast<int>(Engine::mixer()->numChannels()); ++i)
		{
			if (i == m_channelIndex) { continue; }

			auto* mixer = Engine::mixer();
			auto* route = mixer->channelSendRoute(m_channelIndex, i);
			const auto destinationName = mixer->mixerChannel(i)->m_name;
			const auto reason = route ? QString{}
				: m_mixerView->routeBlockReason(m_channelIndex, i);
			auto* action = sendsMenu.addAction(
				tr("Send to %1: %2").arg(i).arg(destinationName));
			action->setCheckable(true);
			action->setChecked(route != nullptr);
			action->setEnabled(route != nullptr || reason.isEmpty());
			if (route)
			{
				auto help = tr("Amount: %1%").arg(
					route->amount()->value() * 100, 0, 'f', 0);
				if (!route->channelMappingValid())
				{
					help += tr("\nInvalid mapping: %1").arg(route->channelMappingError());
				}
				else if (route->channelMapping().isExplicit())
				{
					help += tr("\nExplicit channel mapping");
				}
				else { help += tr("\nAutomatic layout conversion"); }
				action->setToolTip(help);
			}
			else if (!reason.isEmpty()) { action->setToolTip(reason); }

			connect(action, &QAction::triggered, this, [this, i] {
				auto* currentMixer = Engine::mixer();
				if (currentMixer->channelSendRoute(m_channelIndex, i))
				{
					currentMixer->deleteChannelSend(m_channelIndex, i);
				}
				else { currentMixer->createChannelSend(m_channelIndex, i); }
				Engine::getSong()->setModified();
				m_mixerView->setCurrentMixerChannel(m_channelIndex);
			});

			if (!route) { continue; }

			auto* mappingMenu = sendsMenu.addMenu(
				tr("Mapping to %1...").arg(destinationName));
			if (!route->channelMappingValid())
			{
				auto* errorAction = mappingMenu->addAction(
					tr("Invalid: %1").arg(route->channelMappingError()));
				errorAction->setEnabled(false);
			}
			mappingMenu->addAction(tr("Edit explicit mapping..."), this, [this, i] {
				auto* currentMixer = Engine::mixer();
				auto* currentRoute = currentMixer->channelSendRoute(m_channelIndex, i);
				if (!currentRoute) { return; }
				const auto description = tr("Map %1 (%2 channels) to %3 (%4 channels). "
					"Leave the table empty to silence this send.")
					.arg(currentRoute->sender()->m_name)
					.arg(currentRoute->sender()->channelLayout().displayName())
					.arg(currentRoute->receiver()->m_name)
					.arg(currentRoute->receiver()->channelLayout().displayName());
				const auto edited = editAudioChannelMapping(this, tr("Send channel mapping"),
					description,
					currentRoute->sender()->channelLayout().channels(),
					currentRoute->receiver()->channelLayout().channels(),
					currentRoute->channelMapping());
				if (!edited) { return; }
				const auto& mapping = *edited;
				const auto error = currentRoute->setChannelMapping(mapping)
					? QString{} : mapping.validationError(
						currentRoute->sender()->channelLayout().channels(),
						currentRoute->receiver()->channelLayout().channels());
				if (!error.isEmpty())
				{
					QMessageBox::warning(this, tr("Invalid channel mapping"), error);
					return;
				}
				Engine::getSong()->setModified();
				m_mixerView->setCurrentMixerChannel(m_channelIndex);
			});
			auto* resetAction = mappingMenu->addAction(
				tr("Use automatic layout conversion"));
			resetAction->setEnabled(route->channelMapping().isExplicit());
			connect(resetAction, &QAction::triggered, this, [this, i] {
				auto* currentMixer = Engine::mixer();
				if (auto* currentRoute = currentMixer->channelSendRoute(m_channelIndex, i))
				{
					currentRoute->setChannelMapping(AudioChannelMapping{});
					Engine::getSong()->setModified();
					m_mixerView->setCurrentMixerChannel(m_channelIndex);
				}
			});
		}
		contextMenu->addMenu(&sendsMenu);
	}

	contextMenu->addSeparator();

	if (!isMasterChannel()) // no remove-option in master
	{
		contextMenu->addAction(
			embed::getIconPixmap("cancel"), tr("R&emove channel"), this, &MixerChannelView::removeChannel);
		contextMenu->addSeparator();
	}

	contextMenu->addAction(
		embed::getIconPixmap("cancel"), tr("Remove &unused channels"), this, &MixerChannelView::removeUnusedChannels);
	contextMenu->addSeparator();

	auto colorMenu = QMenu{tr("Color"), this};
	colorMenu.setIcon(embed::getIconPixmap("colorize"));
	colorMenu.addAction(tr("Change"), this, &MixerChannelView::selectColor);
	colorMenu.addAction(tr("Reset"), this, &MixerChannelView::resetColor);
	colorMenu.addAction(tr("Pick random"), this, &MixerChannelView::randomizeColor);
	contextMenu->addMenu(&colorMenu);

	contextMenu->exec(QCursor::pos());
	delete contextMenu;
}

void MixerChannelView::paintEvent(QPaintEvent*)
{
	static constexpr auto innerBorderSize = 3;
	static constexpr auto outerBorderSize = 1;

	const auto channel = this->mixerChannel();
	const auto isActive = m_mixerView->currentMixerChannel() == this;
	const auto width = rect().width();
	const auto height = rect().height();
	auto painter = QPainter{this};

	if (channel->color().has_value() && !channel->m_muteModel.value())
	{
		painter.fillRect(rect(), channel->color()->darker(isActive ? 120 : 150));
	}
	else { painter.fillRect(rect(), isActive ? backgroundActive().color() : painter.background().color()); }

	// inner border
	painter.setPen(isActive ? strokeInnerActive() : strokeInnerInactive());
	painter.drawRect(1, 1, width - innerBorderSize, height - innerBorderSize);

	// outer border
	painter.setPen(isActive ? strokeOuterActive() : strokeOuterInactive());
	painter.drawRect(0, 0, width - outerBorderSize, height - outerBorderSize);

	// Glowing neon top bar + ambient downward light spill on active channel strip
	if (isActive)
	{
		QLinearGradient spill(0, 2, 0, 22);
		spill.setColorAt(0.0, theme::withAlpha(theme::neonCyan(), 58));
		spill.setColorAt(0.45, theme::withAlpha(theme::neonCyan(), 18));
		spill.setColorAt(1.0, Qt::transparent);
		painter.fillRect(QRectF(2, 2, width - 4, 20), spill);
		theme::drawNeonLine(painter, QLineF(2, 1.5, width - 3, 1.5), theme::neonCyan(), 2.2, 1.35);
	}
}

void MixerChannelView::mousePressEvent(QMouseEvent*)
{
	if (m_mixerView->currentMixerChannel() != this) { m_mixerView->setCurrentMixerChannel(this); }
}

void MixerChannelView::mouseDoubleClickEvent(QMouseEvent*)
{
	renameChannel();
}

void MixerChannelView::keyPressEvent(QKeyEvent* ke)
{
	if (ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Return)
	{
		if (m_inRename)
		{
			renameFinished();
		}
	}
	else
	{
		ke->ignore();
	}
}

void MixerChannelView::setChannelIndex(int index)
{
	m_channelNumberLcd->setValue(index);
	m_channelIndex = index;
	updateChannelLayoutUi();
}

void MixerChannelView::renameChannel()
{
	m_inRename = true;
	setToolTip("");
	m_renameLineEdit->setAttribute(Qt::WA_TransparentForMouseEvents, false);
	m_renameLineEdit->setReadOnly(false);
	m_renameLineEdit->setText(mixerChannel()->m_name);
	m_renameLineEdit->selectAll();
	m_renameLineEdit->setFocus();
}

void MixerChannelView::renameFinished()
{
	m_inRename = false;

	m_renameLineEdit->deselect();
	m_renameLineEdit->setReadOnly(true);
	m_renameLineEdit->setAttribute(Qt::WA_TransparentForMouseEvents, true);

	auto newName = m_renameLineEdit->text();
	setFocus();

	const auto mc = mixerChannel();
	if (!newName.isEmpty() && mc->m_name != newName)
	{
		mc->m_name = newName;
		Engine::getSong()->setModified();
	}
	m_renameLineEdit->setText(elideName(mc->m_name));

	updateToolTip();
}

void MixerChannelView::resetColor()
{
	mixerChannel()->setColor(std::nullopt);
	Engine::getSong()->setModified();
	update();
}

void MixerChannelView::selectColor()
{
	const auto channel = this->mixerChannel();

	const auto initialColor = channel->color().value_or(backgroundActive().color());
	const auto* colorChooser = ColorChooser{this}.withPalette(ColorChooser::Palette::Mixer);
	const auto newColor = colorChooser->getColor(initialColor);

	if (!newColor.isValid()) { return; }

	channel->setColor(newColor);

	Engine::getSong()->setModified();
	update();
}

void MixerChannelView::randomizeColor()
{
	auto channel = mixerChannel();
	channel->setColor(ColorChooser::getPalette(ColorChooser::Palette::Mixer)[fastRand(48)]);
	Engine::getSong()->setModified();
	update();
}

bool MixerChannelView::confirmRemoval(int index)
{
	// if config variable is set to false, there is no need for user confirmation
	bool needConfirm = ConfigManager::inst()->value("ui", "mixerchanneldeletionwarning", "1").toInt();
	if (!needConfirm) { return true; }

	// is the channel is not in use, there is no need for user confirmation
	if (!getGUI()->mixerView()->getMixer()->isChannelInUse(index)) { return true; }

	QString messageRemoveTrack = tr("This Mixer Channel is being used.\n"
									"Are you sure you want to remove this channel?\n\n"
									"Warning: This operation can not be undone.");

	QString messageTitleRemoveTrack = tr("Confirm removal");
	QString askAgainText = tr("Don't ask again");
	auto askAgainCheckBox = new QCheckBox(askAgainText, nullptr);
	auto onCheckedStateChanged = [](auto state) {
		// Invert button state, if it's checked we *shouldn't* ask again
		ConfigManager::inst()->setValue("ui", "mixerchanneldeletionwarning", state != Qt::Unchecked ? "0" : "1");
	};

#if (QT_VERSION >= QT_VERSION_CHECK(6, 7, 0))
	connect(askAgainCheckBox, &QCheckBox::checkStateChanged, onCheckedStateChanged);
#else
	connect(askAgainCheckBox, &QCheckBox::stateChanged, onCheckedStateChanged);
#endif

	QMessageBox mb;
	mb.setText(messageRemoveTrack);
	mb.setWindowTitle(messageTitleRemoveTrack);
	mb.setIcon(QMessageBox::Warning);
	mb.addButton(QMessageBox::Cancel);
	mb.addButton(QMessageBox::Ok);
	mb.setCheckBox(askAgainCheckBox);
	mb.setDefaultButton(QMessageBox::Cancel);

	int answer = mb.exec();

	return answer == QMessageBox::Ok;
}

void MixerChannelView::removeChannel()
{
	if (!confirmRemoval(m_channelIndex)) { return; }
	auto mix = getGUI()->mixerView();
	mix->deleteChannel(m_channelIndex);
}

void MixerChannelView::removeUnusedChannels()
{
	auto mix = getGUI()->mixerView();
	mix->deleteUnusedChannels();
}

void MixerChannelView::moveChannelLeft()
{
	auto mix = getGUI()->mixerView();
	mix->moveChannelLeft(m_channelIndex);
}

void MixerChannelView::moveChannelRight()
{
	auto mix = getGUI()->mixerView();
	mix->moveChannelRight(m_channelIndex);
}

QString MixerChannelView::elideName(const QString& name)
{
	const int maxTextWidth = std::max(40, m_renameLineEdit->width() - 6);
	const auto metrics = QFontMetrics{m_renameLineEdit->font()};
	return metrics.elidedText(name, Qt::ElideRight, maxTextWidth);
}

void MixerChannelView::updateToolTip()
{
	const auto channel = mixerChannel();
	setToolTip(QStringLiteral("%1\n%2").arg(channel->m_name,
		channel->channelLayout().displayName()));
}

void MixerChannelView::updateChannelLayoutUi()
{
	updateToolTip();
	const auto* channel = mixerChannel();
	if (!channel) { return; }

	const auto& layout = channel->channelLayout();
	if (m_fader) { m_fader->setChannelLayout(layout); }
	if (!m_layoutBadge) { return; }

	QString badgeText;
	if (layout == AudioChannelLayout::mono()) { badgeText = tr("M"); }
	else if (layout == AudioChannelLayout::stereo()) { badgeText = tr("ST"); }
	else if (layout.isDiscrete()) { badgeText = QStringLiteral("%1ch").arg(layout.channels()); }
	else { badgeText = layout.toString(); }

	m_layoutBadge->setText(badgeText);
	m_layoutBadge->setToolTip(tr("Channel layout: %1\nClick to change layout").arg(layout.displayName()));

	const bool surround = layout.channels() > DEFAULT_CHANNELS;
	const bool mono = layout.channels() == 1;
	m_layoutBadge->setStyleSheet(surround ? kBadgeSurroundStyle
		: (mono ? kBadgeMonoStyle : kBadgeStereoStyle));

	updateHrtfUi();
	updateGeometry();
}

void MixerChannelView::updateHrtfUi()
{
	if (!m_hrtfButton) { return; }
	const auto* channel = mixerChannel();
	const bool surround = channel && channel->channelLayout().channels() > DEFAULT_CHANNELS;
	m_hrtfButton->setVisible(surround);
	const bool enabled = Engine::audioEngine() && Engine::audioEngine()->hrtfEnabled();
	if (m_hrtfButton->isChecked() != enabled)
	{
		const QSignalBlocker blocker(m_hrtfButton);
		m_hrtfButton->setChecked(enabled);
	}
	if (enabled)
	{
		m_hrtfButton->setStyleSheet(kHrtfOnStyle);
		m_hrtfButton->setToolTip(tr("HRTF Binaural Monitoring: ON\n"
			"Spatializing %1 surround output for stereo headphones.\n"
			"Does not affect native surround project export.")
			.arg(channel ? channel->channelLayout().displayName() : tr("surround")));
	}
	else
	{
		m_hrtfButton->setStyleSheet(kHrtfOffStyle);
		m_hrtfButton->setToolTip(tr("HRTF Binaural Monitoring: OFF\n"
			"Enable for headphone-accurate surround spatialization during playback."));
	}
}

void MixerChannelView::populateChannelLayoutMenu(QMenu& layoutMenu)
{
	auto* layoutGroup = new QActionGroup(&layoutMenu);
	layoutGroup->setExclusive(true);
	const auto& presets = AudioChannelLayout::presets();
	const auto currentLayout = AudioChannelLayout::presetIndex(mixerChannel()->channelLayout());
	for (int index = 0; index < static_cast<int>(presets.size()); ++index)
	{
		auto* action = layoutMenu.addAction(presets[static_cast<std::size_t>(index)].name);
		action->setCheckable(true);
		action->setChecked(index == currentLayout);
		layoutGroup->addAction(action);
		connect(action, &QAction::triggered, this, [this, index] {
			mixerChannel()->setChannelLayout(AudioChannelLayout::fromPresetIndex(index));
			Engine::getSong()->setModified();
			// A layout change can invalidate sends in either direction.
			m_mixerView->setCurrentMixerChannel(m_channelIndex);
		});
	}
}

void MixerChannelView::openChannelLayoutMenu()
{
	QMenu layoutMenu(this);
	populateChannelLayoutMenu(layoutMenu);
	layoutMenu.exec(m_layoutBadge->mapToGlobal(QPoint(0, m_layoutBadge->height())));
}

MixerChannel* MixerChannelView::mixerChannel() const
{
	return Engine::mixer()->mixerChannel(m_channelIndex);
}

void MixerChannelView::reset()
{
	m_peakIndicator->resetPeakToMinusInf();
	updateChannelLayoutUi();
}

} // namespace mxm::gui
