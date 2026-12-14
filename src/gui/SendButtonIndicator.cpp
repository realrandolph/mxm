#include "SendButtonIndicator.h"

#include <QPainter>
#include <QPainterPath>

#include "Engine.h"
#include "Mixer.h"
#include "MixerChannelView.h"
#include "MixerView.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

SendButtonIndicator::SendButtonIndicator(QWidget* parent, MixerChannelView* owner, MixerView* mv) :
	QAbstractButton(parent),
	m_parent(owner),
	m_mv(mv)
{
	setFocusPolicy(Qt::StrongFocus);
	setCursor(Qt::PointingHandCursor);
	setAttribute(Qt::WA_Hover, true);
	setFixedSize(44, 18);
	connect(this, &QAbstractButton::clicked, this, &SendButtonIndicator::toggleSend);
}

void SendButtonIndicator::toggleSend()
{
	Mixer* mix = Engine::mixer();
	const int from = m_mv->currentMixerChannel()->channelIndex();
	const int to = m_parent->channelIndex();
	if (mix->channelSendModel(from, to) == nullptr)
	{
		mix->createChannelSend(from, to);
	}
	else
	{
		mix->deleteChannelSend(from, to);
	}

	Engine::getSong()->setModified();
	m_mv->updateMixerChannel(to);
}

void SendButtonIndicator::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const QRectF r = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
	const QPainterPath pill = theme::chamferedRectPath(r, 3.0);
	const bool enabled = isEnabled();
	const bool hovered = enabled && underMouse();

	if (m_sendActive)
	{
		// Soft outer cyan bloom
		p.setPen(QPen(theme::withAlpha(theme::neonCyan(), 55), 2.5));
		p.setBrush(Qt::NoBrush);
		p.drawPath(pill);

		p.setBrush(theme::withAlpha(theme::neonCyan(), hovered ? 52 : 36));
		p.setPen(QPen(theme::neonCyan(), 1.0));
		p.drawPath(pill);
	}
	else if (enabled)
	{
		p.setBrush(hovered ? theme::elevatedBg() : theme::recessedBg());
		p.setPen(QPen(hovered ? theme::neonCyan() : theme::hairlineBright(), 1.0));
		p.drawPath(pill);
	}
	else
	{
		p.setBrush(theme::recessedBg());
		p.setPen(QPen(theme::hairline(), 1.0));
		p.drawPath(pill);
	}

	// Crisp vector upward chevron on the right side
	const QColor ink = m_sendActive
		? theme::neonCyan()
		: (enabled ? (hovered ? theme::textPrimary() : theme::textSecondary())
			: theme::textMuted());

	p.setFont(theme::microLegendFont(font(), 8, true));
	p.setPen(ink);
	const QRectF textRect = r.adjusted(4.0, 0.0, -11.0, 0.0);
	p.drawText(textRect, Qt::AlignCenter, tr("SEND"));

	const qreal ax = r.right() - 6.5;
	const qreal ay = r.center().y();
	const QPointF chevron[3] = {
		QPointF(ax - 2.6, ay + 1.5),
		QPointF(ax, ay - 1.8),
		QPointF(ax + 2.6, ay + 1.5)
	};
	p.setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPolyline(chevron, 3);

	if (hasFocus())
	{
		p.setPen(QPen(theme::neonCyan(), 1.0, Qt::DotLine));
		p.setBrush(Qt::NoBrush);
		p.drawPath(pill);
	}
}

void SendButtonIndicator::setRouteState(bool active, bool enabled, const QString& text)
{
	m_sendActive = active;
	setEnabled(enabled);
	setToolTip(text);
	setAccessibleName(text);
	update();
}

} // namespace mxm::gui
