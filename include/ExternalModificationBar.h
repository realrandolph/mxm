/*
 * ExternalModificationBar.h - non-interrupting warning bar for external project edits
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
 * License along with MXM; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#ifndef MXM_GUI_EXTERNAL_MODIFICATION_BAR_H
#define MXM_GUI_EXTERNAL_MODIFICATION_BAR_H

#include <QString>
#include <QWidget>

#include "mxm_export.h"

class QLabel;
class QPushButton;

namespace mxm::gui
{

//! Top-of-workspace warning bar shown when the canonical .mmp file changes
//! outside MXM. Offers switching to the disk version and an easy dismissal.
class MXM_EXPORT ExternalModificationBar : public QWidget
{
	Q_OBJECT

public:
	explicit ExternalModificationBar(QWidget* parent = nullptr);
	~ExternalModificationBar() override = default;

	void showWarning(const QString& message, bool diskVersionAvailable = true);
	void hideWarning();
	bool isWarningShown() const { return m_warningShown; }
	QString message() const;
	void setBusy(bool busy);

signals:
	void switchToDiskRequested();
	void dismissRequested();

private:
	QLabel* m_cueLabel = nullptr;
	QLabel* m_messageLabel = nullptr;
	QPushButton* m_switchButton = nullptr;
	QPushButton* m_dismissButton = nullptr;
	bool m_warningShown = false;
	bool m_diskVersionAvailable = true;
	bool m_busy = false;
};

} // namespace mxm::gui

#endif // MXM_GUI_EXTERNAL_MODIFICATION_BAR_H
