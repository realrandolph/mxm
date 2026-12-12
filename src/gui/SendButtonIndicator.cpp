#include "SendButtonIndicator.h"

#include <QPainter>

#include "Engine.h"
#include "Mixer.h"
#include "MixerChannelView.h"
#include "MixerView.h"
#include "Song.h"

namespace mxm::gui
{

SendButtonIndicator::SendButtonIndicator(QWidget* parent, MixerChannelView* owner, MixerView* mv) :
	QAbstractButton(parent),
	m_parent(owner),
	m_mv(mv)
{
	setFocusPolicy(Qt::StrongFocus);
	setCursor(Qt::PointingHandCursor);
	setFixedSize(m_qpmOff.size() / m_qpmOff.devicePixelRatio());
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
	QPainter painter{this};
	if (!isEnabled()) { painter.setOpacity(0.4f); }
	painter.drawPixmap(0, 0, m_sendActive ? m_qpmOn : m_qpmOff);

	if (hasFocus())
	{
		painter.setPen(palette().color(QPalette::Highlight));
		painter.drawRect(rect().adjusted(0, 0, -1, -1));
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
