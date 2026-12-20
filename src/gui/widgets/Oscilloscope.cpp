/*
 * Oscilloscope.cpp - procedural glowing phosphor master oscilloscope
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2026 MXM contributors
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
 */

#include <QMouseEvent>
#include <QPainter>

#include "Oscilloscope.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

Oscilloscope::Oscilloscope(QWidget* parent)
	: QWidget(parent)
	, m_points(new QPointF[Engine::audioEngine()->framesPerPeriod()])
	, m_active(false)
	, m_leftChannelColor(theme::neonCyan())
	, m_rightChannelColor(theme::bebopAmber())
	, m_otherChannelsColor(theme::synthViolet())
	, m_clippingColor(theme::signalRed())
{
	setMinimumSize(minimumSizeHint());
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	setCursor(Qt::PointingHandCursor);

	const f_cnt_t frames = Engine::audioEngine()->framesPerPeriod();
	m_buffer = new SampleFrame[frames];
	zeroSampleFrames(m_buffer, frames);

	setActive(ConfigManager::inst()->value("ui", "displaywaveform", "1").toInt() != 0);
	setToolTip(tr("Master Oscilloscope (click to toggle)"));
	setAccessibleName(tr("Master oscilloscope"));
}

Oscilloscope::~Oscilloscope()
{
	delete[] m_buffer;
	delete[] m_points;
}

void Oscilloscope::updateFromEngine()
{
	if (!Engine::getSong()->isExporting())
	{
		Engine::audioEngine()->copyRenderedMasterStereo(
			m_buffer, Engine::audioEngine()->framesPerPeriod());
	}
	update();
}

void Oscilloscope::setActive(bool active)
{
	if (m_active == active) { return; }
	m_active = active;
	if (m_active)
	{
		connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate,
			this, &Oscilloscope::updateFromEngine, Qt::UniqueConnection);
	}
	else
	{
		disconnect(getGUI()->mainWindow(), &MainWindow::periodicUpdate,
			this, &Oscilloscope::updateFromEngine);
		update();
	}
}

void Oscilloscope::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	const QPainterPath bay = theme::chamferedRectPath(frameRect, 5.0, false);

	// Recessed obsidian CRT chamber
	p.setPen(Qt::NoPen);
	p.setBrush(theme::voidBg());
	p.drawPath(bay);

	p.save();
	p.setClipPath(bay);

	// Subtle cockpit graticule lines
	const qreal midY = frameRect.center().y();
	p.setPen(QPen(theme::withAlpha(theme::hairline(), 150), 1.0));
	p.drawLine(QPointF(frameRect.left() + 3, midY), QPointF(frameRect.right() - 3, midY));
	p.setPen(QPen(theme::withAlpha(theme::hairline(), 85), 1.0, Qt::DotLine));
	for (int i = 1; i <= 3; ++i)
	{
		const qreal gx = frameRect.left() + frameRect.width() * (i / 4.0);
		p.drawLine(QPointF(gx, frameRect.top() + 3), QPointF(gx, frameRect.bottom() - 3));
	}

	if (m_active && !Engine::getSong()->isExporting())
	{
		// Ambient CRT phosphor chamber glow when active
		QLinearGradient chamberGlow(frameRect.topLeft(), frameRect.bottomLeft());
		chamberGlow.setColorAt(0.0, theme::withAlpha(leftChannelColor(), 26));
		chamberGlow.setColorAt(0.28, Qt::transparent);
		chamberGlow.setColorAt(0.72, Qt::transparent);
		chamberGlow.setColorAt(1.0, theme::withAlpha(rightChannelColor(), 18));
		p.fillRect(frameRect, chamberGlow);

		AudioEngine const* audioEngine = Engine::audioEngine();
		const float masterOutput = audioEngine->masterGain();
		const f_cnt_t frames = audioEngine->framesPerPeriod();
		const SampleFrame peakValues = getAbsPeakValues(m_buffer, frames);

		const bool leftChannelClips = clips(peakValues.left() * masterOutput);
		const bool rightChannelClips = clips(peakValues.right() * masterOutput);

		const qreal w = frameRect.width() - 8.0;
		const qreal xd = frames > 1 ? w / static_cast<qreal>(frames - 1) : 0.0;
		const qreal halfH = -(frameRect.height() - 10.0) * 0.44 * static_cast<qreal>(masterOutput);
		const qreal xBase = frameRect.left() + 4.0;

		for (ch_cnt_t ch = 0; ch < DEFAULT_CHANNELS; ++ch)
		{
			const QColor color = ch == 0
				? (leftChannelClips ? clippingColor() : leftChannelColor())
				: (ch == 1
					? (rightChannelClips ? clippingColor() : rightChannelColor())
					: otherChannelsColor());

			for (std::size_t frame = 0; frame < frames; ++frame)
			{
				const sample_t clippedSample = AudioEngine::clip(m_buffer[frame][ch]);
				m_points[frame] = QPointF(
					xBase + static_cast<qreal>(frame) * xd,
					midY + static_cast<qreal>(clippedSample) * halfH);
			}
			theme::drawNeonPolyline(p, m_points, static_cast<int>(frames), color, 1.25, 1.35);
		}
	}
	else
	{
		p.setFont(theme::microLegendFont(font(), 9, true));
		p.setPen(theme::textMuted());
		p.drawText(frameRect, Qt::AlignCenter, tr("SCOPE // OFF"));
	}

	p.restore();

	// Crisp hairline border with illuminated cyan glow when active
	p.setBrush(Qt::NoBrush);
	if (m_active)
	{
		p.setPen(QPen(theme::withAlpha(leftChannelColor(), 45), 2.8));
		p.drawPath(bay);
		p.setPen(QPen(theme::withAlpha(leftChannelColor(), 135), 1.0));
		p.drawPath(bay);
	}
	else
	{
		p.setPen(QPen(theme::hairline(), 1.0));
		p.drawPath(bay);
	}
}

void Oscilloscope::mousePressEvent(QMouseEvent* me)
{
	if (me->button() == Qt::LeftButton)
	{
		setActive(!m_active);
	}
}

bool Oscilloscope::clips(float level) const
{
	return level > 1.0f;
}

} // namespace mxm::gui
