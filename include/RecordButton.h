/*
 * RecordButton.h - shared ARM/REC control for track headers
 *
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
 *
 */

#ifndef MXM_GUI_RECORD_BUTTON_H
#define MXM_GUI_RECORD_BUTTON_H

#include <functional>
#include <utility>

#include <QString>
#include <QStyle>
#include <QToolButton>

#include "Engine.h"
#include "RecordingSession.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm
{

class Track;

namespace gui
{

namespace detail
{

inline void applyRecordButtonState(QToolButton* button, bool armed,
	bool recording, bool enabled, const QString& armToolTip)
{
	if (button->property("armed").toBool() != armed
		|| button->property("recording").toBool() != recording)
	{
		button->setProperty("armed", armed);
		button->setProperty("recording", recording);
		button->style()->unpolish(button);
		button->style()->polish(button);
		// Do not call setDown(false) on every periodic refresh: it cancels an
		// in-progress mouse press before QToolButton emits clicked().
		button->setDown(recording);
	}
	const QString label = recording ? QObject::tr("REC") : armed ? QObject::tr("ARMED")
		: QObject::tr("ARM");
	if (button->text() != label) { button->setText(label); }
	const QString tip = !armToolTip.isEmpty() ? armToolTip
		: armed ? QObject::tr("Armed. Start recording from the Song Editor Record button.")
			: button->property("armToolTip").toString();
	if (button->toolTip() != tip) { button->setToolTip(tip); }
	if (button->isEnabled() != enabled) { button->setEnabled(enabled); }
}

inline const QString& recordButtonStyleSheet()
{
	static const QString style = QStringLiteral(
		"QToolButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 0; font-size: %4px; font-weight: 600; }"
		"QToolButton:hover { background-color: %5; color: #ffffff; border-color: %3; }"
		"QToolButton:disabled { background-color: %6; color: %7; border: 1px solid %8; }"
		"QToolButton[armed=\"true\"] { background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5, stop:0 %9, stop:0.65 %10, stop:1 %11); color: %12; border: 1px solid %13; }"
		"QToolButton[recording=\"true\"] { background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5, stop:0 %14, stop:0.6 %13, stop:1 %15); color: #ffffff; border: 1px solid %16; }")
		.arg(theme::cssColor(theme::chassisBg()),
			theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::hairlineBright()),
			QString::number(theme::FontSizeMicro),
			theme::cssColor(theme::hoverBg()),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::textMuted()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(theme::withAlpha(theme::signalRed().lighter(115), 145)),
			theme::cssColor(theme::withAlpha(theme::signalRed(), 82)),
			theme::cssColor(theme::withAlpha(theme::signalRed().darker(140), 55)),
			theme::cssColor(theme::signalRed().lighter(145)),
			theme::cssColor(theme::signalRed()),
			theme::cssColor(theme::signalRed().lighter(120)),
			theme::cssColor(theme::signalRed().darker(125)),
			theme::cssColor(theme::signalRed().lighter(155)));
	return style;
}

} // namespace detail

//! Create the compact ARM/REC control shared by track headers.
inline QToolButton* createRecordButton(Track* track, QWidget* parent,
	const QString& accessibleName, const QString& armToolTip,
	std::function<void()> onToggled)
{
	auto* button = new QToolButton(parent);
	button->setObjectName("recordButton");
	button->setText(QObject::tr("ARM"));
	button->setToolButtonStyle(Qt::ToolButtonTextOnly);
	button->setCheckable(false);
	button->setFixedSize(42, 18);
	button->setAccessibleName(accessibleName);
	button->setProperty("armToolTip", armToolTip);
	button->setStyleSheet(detail::recordButtonStyleSheet());
	QObject::connect(button, &QToolButton::clicked, button,
		[track, onToggled = std::move(onToggled)] {
			auto& recording = Engine::getSong()->recording();
			recording.setArmed(track, !recording.isArmed(track));
			if (onToggled) { onToggled(); }
		});
	return button;
}

//! Reflect the shared recording session's arm and capture state.
inline void updateRecordButton(QToolButton* button, Track* track,
	bool enabled = true, const QString& armToolTip = {})
{
	const auto& recording = Engine::getSong()->recording();
	const bool armed = recording.isArmed(track);
	detail::applyRecordButtonState(button, armed, recording.isCapturing() && armed,
		enabled, armToolTip);
}

//! Reflect a track that owns its recording flag (audio tracks).
inline void updateRecordButton(QToolButton* button, Track* track,
	bool recording, bool enabled, const QString& armToolTip)
{
	detail::applyRecordButtonState(button,
		Engine::getSong()->recording().isArmed(track), recording, enabled,
		armToolTip);
}

} // namespace gui

} // namespace mxm

#endif // MXM_GUI_RECORD_BUTTON_H
