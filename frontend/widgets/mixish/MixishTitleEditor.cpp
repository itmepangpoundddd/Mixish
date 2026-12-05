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

#include "MixishTitleEditor.hpp"
#include "MixishTheme.hpp"

#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>

#include <cstring>

#include "moc_MixishTitleEditor.cpp"

namespace {

constexpr const char *kLayoutLowerThird = "lower_third";
constexpr const char *kLayoutFullscreen = "fullscreen";
constexpr const char *kLayoutTicker = "ticker";

struct TitleSettings {
	QString headline = QStringLiteral("Headline");
	QString subline = QStringLiteral("Subline");
	QString layout = QString::fromLatin1(kLayoutLowerThird);
	QString face;
	int size = 96;
	int color = 0xFFFFFF;
	int backgroundColor = 0x101010;
	int backgroundOpacity = 70;
	int margin = 8;
};

QString DefaultFace()
{
	static const QString face = []() {
		const QStringList families = QFontDatabase::families();
		for (const char *candidate : {"Leelawadee UI", "Segoe UI"}) {
			const QString family = QString::fromLatin1(candidate);
			if (families.contains(family))
				return family;
		}
		return QString();
	}();
	return face;
}

QString FaceOrFallback(const QString &face)
{
	return face.isEmpty() ? DefaultFace() : face;
}

/* Title colors are stored as 0xRRGGBB (what QColor and the private settings
 * use), but OBS's text source stores its colors as 0xAABBGGRR. */
int RgbToObsColor(int rgb)
{
	return ((rgb & 0x0000FF) << 16) | (rgb & 0x00FF00) | ((rgb >> 16) & 0x0000FF);
}

TitleSettings ReadSettings(obs_source_t *source)
{
	TitleSettings settings;
	if (!source)
		return settings;

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (!data)
		return settings;

	if (obs_data_has_user_value(data, "mixish_title_headline"))
		settings.headline = QString::fromUtf8(obs_data_get_string(data, "mixish_title_headline"));
	if (obs_data_has_user_value(data, "mixish_title_subline"))
		settings.subline = QString::fromUtf8(obs_data_get_string(data, "mixish_title_subline"));
	if (obs_data_has_user_value(data, "mixish_title_layout"))
		settings.layout = QString::fromUtf8(obs_data_get_string(data, "mixish_title_layout"));
	if (obs_data_has_user_value(data, "mixish_title_face"))
		settings.face = QString::fromUtf8(obs_data_get_string(data, "mixish_title_face"));
	if (obs_data_has_user_value(data, "mixish_title_size"))
		settings.size = int(obs_data_get_int(data, "mixish_title_size"));
	if (obs_data_has_user_value(data, "mixish_title_color"))
		settings.color = int(obs_data_get_int(data, "mixish_title_color"));
	if (obs_data_has_user_value(data, "mixish_title_bk_color"))
		settings.backgroundColor = int(obs_data_get_int(data, "mixish_title_bk_color"));
	if (obs_data_has_user_value(data, "mixish_title_bk_opacity"))
		settings.backgroundOpacity = int(obs_data_get_int(data, "mixish_title_bk_opacity"));
	if (obs_data_has_user_value(data, "mixish_title_margin"))
		settings.margin = int(obs_data_get_int(data, "mixish_title_margin"));

	return settings;
}

void WriteSettings(obs_source_t *source, const TitleSettings &settings)
{
	if (!source)
		return;

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (!data)
		return;

	obs_data_set_bool(data, "mixish_title", true);
	obs_data_set_string(data, "mixish_title_headline", settings.headline.toUtf8().constData());
	obs_data_set_string(data, "mixish_title_subline", settings.subline.toUtf8().constData());
	obs_data_set_string(data, "mixish_title_layout", settings.layout.toUtf8().constData());
	obs_data_set_string(data, "mixish_title_face", settings.face.toUtf8().constData());
	obs_data_set_int(data, "mixish_title_size", settings.size);
	obs_data_set_int(data, "mixish_title_color", settings.color);
	obs_data_set_int(data, "mixish_title_bk_color", settings.backgroundColor);
	obs_data_set_int(data, "mixish_title_bk_opacity", settings.backgroundOpacity);
	obs_data_set_int(data, "mixish_title_margin", settings.margin);
}

void UpdateColorButton(QPushButton *button, int rgb)
{
	if (!button)
		return;

	const QColor color = QColor::fromRgb(rgb);
	button->setText(color.name(QColor::HexRgb).toUpper());
	button->setStyleSheet(QStringLiteral("background-color: %1; color: %2;")
				      .arg(color.name(),
					   color.lightness() > 128 ? QStringLiteral("#101010")
								   : QStringLiteral("#ffffff")));
}

/* Shrink the requested size until the text fits the preset box. Thai has no
 * spaces, so wrapping must be allowed anywhere, the same way the GDI+ text
 * source wraps it. A ticker stays on one line. */
int FitFontSize(const QString &face, int wanted, const QString &text, int boxWidth, int boxHeight, bool singleLine)
{
	const int minSize = 16;
	int size = wanted;

	while (size > minSize) {
		QFont font(face);
		font.setPixelSize(size);
		QFontMetrics metrics(font);

		const int usableWidth = int(boxWidth * 0.94);
		const int usableHeight = int(boxHeight * 0.94);
		const QRect bounds = metrics.boundingRect(
			QRect(0, 0, usableWidth, singleLine ? 100000 : usableHeight),
			singleLine ? (Qt::TextSingleLine | Qt::AlignLeft)
				   : (Qt::TextWordWrap | Qt::TextWrapAnywhere | Qt::AlignLeft),
			text);

		if (bounds.height() <= usableHeight && (!singleLine || bounds.width() <= usableWidth))
			return size;

		size = int(size * 0.94);
	}

	return minSize;
}

} // namespace

bool MixishTitle::IsTitleSource(obs_source_t *source)
{
	if (!source)
		return false;

	const char *id = obs_source_get_id(source);
	if (!id || std::strcmp(id, "text_gdiplus") != 0)
		return false;

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	return data && obs_data_get_bool(data, "mixish_title");
}

void MixishTitle::WriteDefaults(obs_source_t *source)
{
	WriteSettings(source, TitleSettings());
}

void MixishTitle::Apply(obs_source_t *source, obs_scene_t *scene)
{
	if (!source)
		return;

	const TitleSettings settings = ReadSettings(source);

	obs_video_info ovi = {};
	obs_get_video_info(&ovi);

	const double width = ovi.base_width ? ovi.base_width : 1920;
	const double height = ovi.base_height ? ovi.base_height : 1080;

	int boxWidth = 0;
	int boxHeight = 0;
	int x = 0;
	int y = 0;
	const char *align = "left";
	const char *valign = "center";
	const int marginPx = int(height * settings.margin / 100.0);

	if (settings.layout == QString::fromLatin1(kLayoutFullscreen)) {
		boxWidth = int(width * 0.8);
		boxHeight = int(height * 0.8);
		x = (int(width) - boxWidth) / 2;
		y = (int(height) - boxHeight) / 2;
		align = "center";
		valign = "center";
	} else if (settings.layout == QString::fromLatin1(kLayoutTicker)) {
		boxWidth = int(width * 0.9);
		boxHeight = int(height * 0.16);
		x = int(width * 0.05);
		y = int(height) - boxHeight - marginPx / 2;
		align = "center";
		valign = "center";
	} else {
		boxWidth = int(width * 0.56);
		boxHeight = int(height * 0.26);
		x = int(width * 0.06);
		y = int(height) - boxHeight - marginPx;
		align = "left";
		valign = "center";
	}

	QString text = settings.headline;
	if (!settings.subline.isEmpty()) {
		if (settings.layout == QString::fromLatin1(kLayoutTicker))
			text += QStringLiteral("   \u2022   ") + settings.subline;
		else
			text += QStringLiteral("\n") + settings.subline;
	}

	const double scale = height / 1080.0;
	const bool singleLine = settings.layout == QString::fromLatin1(kLayoutTicker);
	const QString face = FaceOrFallback(settings.face);
	const int requestedSize = qMax(12, int(settings.size * scale));
	const int fontSize = FitFontSize(face, requestedSize, text, boxWidth, boxHeight, singleLine);

	OBSDataAutoRelease data = obs_source_get_settings(source);
	obs_data_set_string(data, "text", text.toUtf8().constData());

	OBSDataAutoRelease font = obs_data_create();
	obs_data_set_string(font, "face", face.toUtf8().constData());
	obs_data_set_string(font, "style", "Regular");
	obs_data_set_int(font, "size", fontSize);
	obs_data_set_int(font, "flags", 0);
	obs_data_set_obj(data, "font", font);

	obs_data_set_int(data, "color", RgbToObsColor(settings.color));
	obs_data_set_int(data, "bk_color", RgbToObsColor(settings.backgroundColor));
	obs_data_set_int(data, "bk_opacity", settings.backgroundOpacity);
	obs_data_set_bool(data, "outline", true);
	obs_data_set_int(data, "outline_color", 0x000000);
	obs_data_set_int(data, "outline_opacity", 100);
	obs_data_set_int(data, "outline_size", qMax(1, fontSize / 16));
	obs_data_set_int(data, "opacity", 100);
	obs_data_set_bool(data, "extents", true);
	obs_data_set_bool(data, "extents_wrap", true);
	obs_data_set_int(data, "extents_cx", boxWidth);
	obs_data_set_int(data, "extents_cy", boxHeight);
	obs_data_set_string(data, "align", align);
	obs_data_set_string(data, "valign", valign);

	obs_source_update(source, data);

	if (!scene)
		return;

	obs_sceneitem_t *item = obs_scene_find_source(scene, obs_source_get_name(source));
	if (item) {
		vec2 pos = {float(x), float(y)};
		/* The layout maths above positions the top-left corner, so the item
		 * must use top-left alignment too. 0 would mean centre. */
		obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
		obs_sceneitem_set_pos(item, &pos);
	}
}

MixishTitleEditor::MixishTitleEditor(OBSSource sceneSource_, OBSSource source_, QWidget *parent)
	: QFrame(parent),
	  sceneSource(sceneSource_),
	  source(source_)
{
	setObjectName(QStringLiteral("mixishTitleEditor"));

	const TitleSettings settings = ReadSettings(source);
	snapshot.headline = settings.headline;
	snapshot.subline = settings.subline;
	snapshot.layout = settings.layout;
	snapshot.face = settings.face;
	snapshot.size = settings.size;
	snapshot.color = settings.color;
	snapshot.backgroundColor = settings.backgroundColor;
	snapshot.backgroundOpacity = settings.backgroundOpacity;
	snapshot.margin = settings.margin;

	BuildUi();
	LoadFromSource();
}

void MixishTitleEditor::BuildUi()
{
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(8);

	auto *group = new QGroupBox(tr("Title"), this);
	auto *form = new QFormLayout(group);
	form->setContentsMargins(10, 8, 10, 10);
	form->setSpacing(6);

	headlineEdit = new QLineEdit(group);
	headlineEdit->setPlaceholderText(tr("Main line, for example a name or a headline"));
	sublineEdit = new QLineEdit(group);
	sublineEdit->setPlaceholderText(tr("Second line, for example a role or a subtitle"));

	layoutBox = new QComboBox(group);
	layoutBox->addItem(tr("Lower third"), QString::fromLatin1(kLayoutLowerThird));
	layoutBox->addItem(tr("Full screen"), QString::fromLatin1(kLayoutFullscreen));
	layoutBox->addItem(tr("Ticker"), QString::fromLatin1(kLayoutTicker));
	layoutBox->setToolTip(tr("Preset placement. The safe margin still applies."));

	fontBox = new QFontComboBox(group);
	fontBox->setWritingSystem(QFontDatabase::Any);

	sizeSpin = new QSpinBox(group);
	sizeSpin->setRange(16, 400);
	sizeSpin->setSuffix(tr(" px"));
	sizeSpin->setToolTip(tr("Font size at 1080p. It scales with the output resolution."));

	marginSpin = new QSpinBox(group);
	marginSpin->setRange(0, 30);
	marginSpin->setSuffix(tr(" %"));
	marginSpin->setToolTip(tr("Safe margin from the edge of the canvas, as a percentage of the height."));

	backgroundSpin = new QSpinBox(group);
	backgroundSpin->setRange(0, 100);
	backgroundSpin->setSuffix(tr(" %"));
	backgroundSpin->setToolTip(tr("Opacity of the box behind the text."));

	colorButton = new QPushButton(group);
	colorButton->setObjectName(QStringLiteral("mixishTitleColor"));
	colorButton->setMinimumWidth(96);
	backgroundColorButton = new QPushButton(group);
	backgroundColorButton->setObjectName(QStringLiteral("mixishTitleBackgroundColor"));
	backgroundColorButton->setMinimumWidth(96);

	for (QWidget *control : {static_cast<QWidget *>(headlineEdit), static_cast<QWidget *>(sublineEdit),
				 static_cast<QWidget *>(layoutBox), static_cast<QWidget *>(fontBox),
				 static_cast<QWidget *>(sizeSpin), static_cast<QWidget *>(marginSpin),
				 static_cast<QWidget *>(backgroundSpin)})
		MixishTheme::SetControl(control);

	form->addRow(tr("Headline"), headlineEdit);
	form->addRow(tr("Subline"), sublineEdit);
	form->addRow(tr("Layout"), layoutBox);
	form->addRow(tr("Font"), fontBox);
	form->addRow(tr("Size"), sizeSpin);
	form->addRow(tr("Text color"), colorButton);
	form->addRow(tr("Background"), backgroundSpin);
	form->addRow(tr("Background color"), backgroundColorButton);
	form->addRow(tr("Safe margin"), marginSpin);

	auto *hint = new QLabel(tr("Changes apply to the live input immediately. Values are saved with the scene collection."),
				group);
	hint->setWordWrap(true);
	MixishTheme::SetRole(hint, "muted");
	form->addRow(hint);

	layout->addWidget(group);
	layout->addStretch(1);

	connect(headlineEdit, &QLineEdit::textEdited, this, &MixishTitleEditor::ApplyLive);
	connect(sublineEdit, &QLineEdit::textEdited, this, &MixishTitleEditor::ApplyLive);
	connect(layoutBox, &QComboBox::currentIndexChanged, this, &MixishTitleEditor::ApplyLive);
	connect(fontBox, &QFontComboBox::currentFontChanged, this, &MixishTitleEditor::ApplyLive);
	connect(sizeSpin, &QSpinBox::valueChanged, this, &MixishTitleEditor::ApplyLive);
	connect(marginSpin, &QSpinBox::valueChanged, this, &MixishTitleEditor::ApplyLive);
	connect(backgroundSpin, &QSpinBox::valueChanged, this, &MixishTitleEditor::ApplyLive);

	connect(colorButton, &QPushButton::clicked, this, [this]() {
		const QColor chosen = QColorDialog::getColor(QColor::fromRgb(textColor), this, tr("Text color"));
		if (!chosen.isValid())
			return;
		textColor = chosen.rgb() & 0xFFFFFF;
		UpdateColorButton(colorButton, textColor);
		ApplyLive();
	});
	connect(backgroundColorButton, &QPushButton::clicked, this, [this]() {
		const QColor chosen =
			QColorDialog::getColor(QColor::fromRgb(backgroundColor), this, tr("Background color"));
		if (!chosen.isValid())
			return;
		backgroundColor = chosen.rgb() & 0xFFFFFF;
		UpdateColorButton(backgroundColorButton, backgroundColor);
		ApplyLive();
	});
}

void MixishTitleEditor::LoadFromSource()
{
	const TitleSettings settings = ReadSettings(source);

	loading = true;
	headlineEdit->setText(settings.headline);
	sublineEdit->setText(settings.subline);

	const int layoutIndex = layoutBox->findData(settings.layout);
	layoutBox->setCurrentIndex(layoutIndex >= 0 ? layoutIndex : 0);

	const QString face = FaceOrFallback(settings.face);
	if (!face.isEmpty())
		fontBox->setCurrentFont(QFont(face));

	sizeSpin->setValue(qBound(sizeSpin->minimum(), settings.size, sizeSpin->maximum()));
	marginSpin->setValue(qBound(marginSpin->minimum(), settings.margin, marginSpin->maximum()));
	backgroundSpin->setValue(qBound(backgroundSpin->minimum(), settings.backgroundOpacity,
					backgroundSpin->maximum()));

	textColor = settings.color;
	backgroundColor = settings.backgroundColor;
	UpdateColorButton(colorButton, textColor);
	UpdateColorButton(backgroundColorButton, backgroundColor);
	loading = false;
}

void MixishTitleEditor::ApplyLive()
{
	if (loading || !source)
		return;

	TitleSettings settings;
	settings.headline = headlineEdit->text();
	settings.subline = sublineEdit->text();
	settings.layout = layoutBox->currentData().toString();
	settings.face = fontBox->currentFont().family();
	settings.size = sizeSpin->value();
	settings.margin = marginSpin->value();
	settings.backgroundOpacity = backgroundSpin->value();
	settings.color = textColor;
	settings.backgroundColor = backgroundColor;

	WriteSettings(source, settings);
	MixishTitle::Apply(source, Scene());
}

void MixishTitleEditor::ResetToDefaults()
{
	if (!source)
		return;

	MixishTitle::WriteDefaults(source);
	LoadFromSource();
	MixishTitle::Apply(source, Scene());
}

void MixishTitleEditor::RestoreSnapshot()
{
	if (!source)
		return;

	TitleSettings settings;
	settings.headline = snapshot.headline;
	settings.subline = snapshot.subline;
	settings.layout = snapshot.layout;
	settings.face = snapshot.face;
	settings.size = snapshot.size;
	settings.color = snapshot.color;
	settings.backgroundColor = snapshot.backgroundColor;
	settings.backgroundOpacity = snapshot.backgroundOpacity;
	settings.margin = snapshot.margin;

	WriteSettings(source, settings);
	LoadFromSource();
	MixishTitle::Apply(source, Scene());
}

obs_scene_t *MixishTitleEditor::Scene() const
{
	return sceneSource ? obs_scene_from_source(sceneSource) : nullptr;
}
