/*
 * MeterDialog.cpp - dialog for entering meter settings
 *
 * Copyright (c) 2008-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/yahoo.com>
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


#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

#include "MeterDialog.h"
#include "MeterModel.h"
#include "LcdSpinBox.h"
#include "UiTheme.h"

namespace mxm::gui
{


MeterDialog::MeterDialog( QWidget * _parent, bool _simple ) :
	QWidget( _parent ),
	ModelView( nullptr, this )
{
	auto vlayout = new QVBoxLayout(this);
	vlayout->setSpacing( _simple ? 1 : 2 );
	vlayout->setContentsMargins(0, 0, 0, 0);

	if (_simple)
	{
		// Compact horizontal "4 / 4" readout for the top master console bay
		auto* row = new QHBoxLayout();
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(3);

		m_numerator = new LcdSpinBox(2, this, tr("Meter Numerator"));
		m_numerator->setToolTip(tr("Meter numerator"));

		auto* slash = new QLabel(QStringLiteral("/"), this);
		slash->setFont(theme::tabularMonoFont(15, true));
		slash->setStyleSheet(QStringLiteral("color: #6b7f9e; background: transparent;"));
		slash->setAlignment(Qt::AlignCenter);

		m_denominator = new LcdSpinBox(2, this, tr("Meter Denominator"));
		m_denominator->setToolTip(tr("Meter denominator"));

		row->addWidget(m_numerator);
		row->addWidget(slash);
		row->addWidget(m_denominator);
		vlayout->addLayout(row);

		auto* legend = new QLabel(tr("TIME SIG"), this);
		legend->setFont(theme::microLegendFont(font(), 9, true));
		legend->setStyleSheet(QStringLiteral("color: #8f9db2; background: transparent;"));
		legend->setAlignment(Qt::AlignCenter);
		vlayout->addWidget(legend);
		return;
	}

	auto num = new QWidget(this);
	auto num_layout = new QHBoxLayout(num);
	num_layout->setSpacing( 0 );
	num_layout->setContentsMargins(0, 0, 0, 0);

	m_numerator = new LcdSpinBox( 2, num, tr( "Meter Numerator" ) );
	m_numerator->setToolTip(tr("Meter numerator"));
	num_layout->addWidget( m_numerator );

	auto num_label = new QLabel(tr("Meter Numerator"), num);
	num_layout->addSpacing( 5 );
	num_layout->addWidget( num_label );
	num_layout->addStretch();

	auto den = new QWidget(this);
	auto den_layout = new QHBoxLayout(den);
	den_layout->setSpacing( 0 );
	den_layout->setContentsMargins(0, 0, 0, 0);

	m_denominator = new LcdSpinBox( 2, den, tr( "Meter Denominator" ) );
	m_denominator->setToolTip(tr("Meter denominator"));
	den_layout->addWidget( m_denominator );

	auto den_label = new QLabel(tr("Meter Denominator"), den);
	den_layout->addSpacing( 5 );
	den_layout->addWidget( den_label );
	den_layout->addStretch();

	vlayout->addSpacing( 3 );
	vlayout->addWidget( num );
	vlayout->addSpacing( 2 );
	vlayout->addWidget( den );
	vlayout->addStretch();
}







void MeterDialog::modelChanged()
{
	auto mm = castModel<MeterModel>();
	m_numerator->setModel( &mm->numeratorModel() );
	m_denominator->setModel( &mm->denominatorModel() );
}


} // namespace mxm::gui
