/*
 * CPULoadWidget.cpp - procedural segmented neon DSP load meter
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <algorithm>
#include <QPainter>

#include "AudioEngine.h"
#include "CPULoadWidget.h"
#include "Engine.h"
#include "UiTheme.h"

namespace mxm::gui
{

CPULoadWidget::CPULoadWidget(QWidget* parent)
	: QWidget(parent)
{
	setMinimumSize(minimumSizeHint());
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

	connect(&m_updateTimer, &QTimer::timeout, this, &CPULoadWidget::updateCpuLoad);
	m_updateTimer.start(100);
}

void CPULoadWidget::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	const QPainterPath bay = theme::chamferedRectPath(frameRect, 4.0, false);

	p.setPen(QPen(theme::hairline(), 1.0));
	p.setBrush(theme::voidBg());
	p.drawPath(bay);

	const int load = std::clamp(m_currentLoad, 0, 100);
	const QColor statusColor = load >= 85
		? theme::signalRed()
		: (load >= 60 ? theme::bebopAmber() : theme::neonCyan());

	// Header row: micro-legend + live tabular %
	const QRectF headerRect(frameRect.left() + 6, frameRect.top() + 3, frameRect.width() - 12, 13);
	p.setFont(theme::microLegendFont(font(), 9, true));
	p.setPen(theme::textSecondary());
	p.drawText(headerRect, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("DSP"));

	p.setFont(theme::tabularMonoFont(10, true));
	p.setPen(theme::withAlpha(statusColor, 55));
	p.drawText(headerRect.translated(-1.0, 0.0), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1%").arg(load));
	p.drawText(headerRect.translated(1.0, 0.0), Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1%").arg(load));
	p.setPen(theme::withAlpha(statusColor, 110));
	p.drawText(headerRect.translated(0, 0.6), Qt::AlignRight | Qt::AlignVCenter,
		QStringLiteral("%1%").arg(load));
	p.setPen(statusColor.lighter(128));
	p.drawText(headerRect, Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1%").arg(load));

	// Segmented glowing neon LED bar
	constexpr int Segments = 16;
	const qreal barLeft = frameRect.left() + 6.0;
	const qreal barTop = frameRect.top() + 19.0;
	const qreal barWidth = std::max(16.0, frameRect.width() - 12.0);
	const qreal barHeight = std::max(6.0, frameRect.bottom() - barTop - 5.0);
	const qreal gap = 2.0;
	const qreal segW = (barWidth - gap * (Segments - 1)) / Segments;
	const int activeSegments = (load * Segments + 50) / 100;

	for (int i = 0; i < Segments; ++i)
	{
		const qreal x = barLeft + i * (segW + gap);
		const QRectF segRect(x, barTop, segW, barHeight);
		const bool lit = i < activeSegments;

		QColor segColor = theme::phosphorGreen();
		if (i >= 13) { segColor = theme::signalRed(); }
		else if (i >= 10) { segColor = theme::bebopAmber(); }
		else if (i >= 5) { segColor = theme::neonCyan(); }

		if (lit)
		{
			p.setPen(Qt::NoPen);
			p.setBrush(theme::withAlpha(segColor, 48));
			p.drawRoundedRect(segRect.adjusted(-2.2, -2.2, 2.2, 2.2), 2.2, 2.2);
			p.setBrush(theme::withAlpha(segColor, 110));
			p.drawRoundedRect(segRect.adjusted(-1.0, -1.0, 1.0, 1.0), 1.5, 1.5);
			p.setBrush(segColor.lighter(118));
			p.drawRoundedRect(segRect, 1.0, 1.0);
		}
		else
		{
			p.setPen(Qt::NoPen);
			p.setBrush(theme::surfaceBg());
			p.drawRoundedRect(segRect, 1.0, 1.0);
		}
	}
}

void CPULoadWidget::updateCpuLoad()
{
	const int newLoad = (m_currentLoad + Engine::audioEngine()->cpuLoad()) / 2;

	if (newLoad != m_currentLoad)
	{
		auto* engine = Engine::audioEngine();
		setToolTip(
			tr("DSP total: %1%").arg(newLoad) + "\n"
			+ tr(" - Notes and setup: %1%").arg(engine->detailLoad(AudioEngineProfiler::DetailType::NoteSetup)) + "\n"
			+ tr(" - Audio graph (instruments & effects): %1%").arg(engine->detailLoad(AudioEngineProfiler::DetailType::Effects)) + "\n"
			+ tr(" - Mixing: %1%").arg(engine->detailLoad(AudioEngineProfiler::DetailType::Mixing))
		);
		m_currentLoad = newLoad;
		update();
	}
}

} // namespace mxm::gui
