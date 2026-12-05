/******************************************************************************
    Copyright (C) 2026 by Mixish contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

#pragma once

#include <obs.hpp>

#include <QFrame>
#include <QString>

class QComboBox;
class QFontComboBox;
class QLineEdit;
class QPushButton;
class QSpinBox;

/* Title input helpers.
 *
 * A Mixish Title is a normal text_gdiplus source whose styling lives in the
 * source's private settings under mixish_title_*. The source sits in its own
 * hidden input scene, so Preview, Program, tiles and the preview all render
 * it like any other input. */
namespace MixishTitle {
bool IsTitleSource(obs_source_t *source);
void WriteDefaults(obs_source_t *source);
void Apply(obs_source_t *source, obs_scene_t *scene);
} // namespace MixishTitle

/* Live editor shown in MixishInputProperties for Title inputs. Every change
 * is written to the private settings and applied to the source immediately. */
class MixishTitleEditor : public QFrame {
	Q_OBJECT

public:
	MixishTitleEditor(OBSSource sceneSource, OBSSource source, QWidget *parent = nullptr);

	void ResetToDefaults();
	void RestoreSnapshot();

private slots:
	void ApplyLive();

private:
	struct Snapshot {
		QString headline;
		QString subline;
		QString layout;
		QString face;
		int size = 96;
		int color = 0xFFFFFF;
		int backgroundColor = 0x101010;
		int backgroundOpacity = 70;
		int margin = 8;
	};

	void BuildUi();
	void LoadFromSource();
	obs_scene_t *Scene() const;

	OBSSource sceneSource;
	OBSSource source;

	QLineEdit *headlineEdit = nullptr;
	QLineEdit *sublineEdit = nullptr;
	QComboBox *layoutBox = nullptr;
	QFontComboBox *fontBox = nullptr;
	QSpinBox *sizeSpin = nullptr;
	QSpinBox *marginSpin = nullptr;
	QSpinBox *backgroundSpin = nullptr;
	QPushButton *colorButton = nullptr;
	QPushButton *backgroundColorButton = nullptr;

	Snapshot snapshot;
	int textColor = 0xFFFFFF;
	int backgroundColor = 0x101010;
	bool loading = false;
};
