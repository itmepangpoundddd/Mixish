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

#include "MixishTitleSelfTest.hpp"
#include "MixishSwitcher.hpp"
#include "MixishTitleEditor.hpp"

#include <obs-frontend-api.h>
#include <obs.hpp>
#include <util/platform.h>

#include <widgets/OBSBasic.hpp>

#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QSpinBox>
#include <QString>
#include <QTextStream>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr const char *kSourceName = "Self Test Title";
constexpr const char *kSceneName = "Self Test Title Scene";

/* Same conversion the editor uses for the text source's colors. */
int ObsColor(int rgb)
{
	return ((rgb & 0x0000FF) << 16) | (rgb & 0x00FF00) | ((rgb >> 16) & 0x0000FF);
}

/* Let the video thread and the UI timers run while the test waits. */
void Pump(int ms)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < ms) {
		QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
		QThread::msleep(1);
	}
}

struct Report {
	QFile file;
	QTextStream out;
	QWidget *window = nullptr;
	bool ok = true;

	explicit Report(const QString &path, QWidget *window_) : file(path), out(&file), window(window_)
	{
		if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
			ok = false;
	}

	void line(const QString &text)
	{
		out << text << '\n';
		out.flush();
	}

	void check(const char *name, bool value, const QString &detail = QString())
	{
		if (!value)
			ok = false;
		line(QStringLiteral("CHECK %1=%2%3")
			     .arg(QString::fromLatin1(name), value ? QStringLiteral("true")
								   : QStringLiteral("false"),
				  detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail)));
	}

	void finish()
	{
		line(ok ? QStringLiteral("RESULT PASS") : QStringLiteral("RESULT FAIL"));
		out.flush();
		file.close();
		blog(LOG_INFO, "[Mixish] title self test: %s", ok ? "PASS" : "FAIL");
		/* Close the way the user does, so OBS runs its normal shutdown.
		 * Queued, so the objects on this stack are gone first. */
		if (window)
			QMetaObject::invokeMethod(window, "close", Qt::QueuedConnection);
		else
			qApp->quit();
	}
};

void Run(MixishSwitcher *switcher, const QString &path)
{
	Report report(path, switcher->GetMain());

	/* The runner throws this scene collection away, so the scene and its
	 * source are left for the normal shutdown to clear instead of being
	 * deleted while they are still on air. */
	OBSScene scene;
	auto quit = [&]() { report.finish(); };
	report.line(QStringLiteral("TITLE SELFTEST"));

	OBSDataAutoRelease settings = obs_data_create();
	OBSSourceAutoRelease source =
		obs_source_create("text_gdiplus", kSourceName, settings, nullptr);
	if (!source) {
		report.check("sourceCreated", false);
		quit();
		return;
	}

	/* The two functions MixishAddInputController::CreateTitleInput uses. */
	MixishTitle::WriteDefaults(source);

	scene = switcher->CreateInputScene(OBSSource(source.Get()), 0, QString::fromLatin1(kSceneName));
	if (!scene) {
		report.check("sceneCreated", false);
		quit();
		return;
	}

	MixishTitle::Apply(source, scene.Get());

	/* Put the scene on air so the live edits are really composited. */
	obs_frontend_set_current_scene(obs_scene_get_source(scene.Get()));
	Pump(1500);

	report.check("sourceCreated", true);
	report.check("isTitleSource", MixishTitle::IsTitleSource(source));

	int privateKeys = 0;
	{
		OBSDataAutoRelease priv = obs_source_get_private_settings(source);
		for (const char *key : {"mixish_title", "mixish_title_headline", "mixish_title_subline",
					"mixish_title_layout", "mixish_title_face", "mixish_title_size",
					"mixish_title_color", "mixish_title_bk_color",
					"mixish_title_bk_opacity", "mixish_title_margin"}) {
			if (obs_data_has_user_value(priv, key))
				++privateKeys;
		}
	}
	report.check("privateKeys", privateKeys == 10, QString::number(privateKeys));

	obs_sceneitem_t *item = obs_scene_find_source(scene.Get(), kSourceName);
	if (!item) {
		report.check("sceneItem", false);
		quit();
		return;
	}
	/* obs_scene_find_source returns a borrowed pointer; releasing it would
	 * destroy the item the scene still owns. */
	const uint32_t alignment = obs_sceneitem_get_alignment(item);
	vec2 pos = {};
	obs_sceneitem_get_pos(item, &pos);
	report.check("alignmentTopLeft", alignment == (OBS_ALIGN_LEFT | OBS_ALIGN_TOP),
		     QString::number(alignment));

	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const double width = ovi.base_width ? ovi.base_width : 1920;
	const double height = ovi.base_height ? ovi.base_height : 1080;
	const double expectedX = int(width * 0.06);
	const double expectedY = int(height) - int(height * 0.26) - int(height * 8 / 100.0);
	report.line(QStringLiteral("SETUP scene=%1 sceneSource=%2 inputSource=%3")
			    .arg(quintptr(scene.Get()), 0, 16)
			    .arg(quintptr(obs_scene_get_source(scene.Get())), 0, 16)
			    .arg(quintptr(source.Get()), 0, 16));
	report.check("lowerThirdPosition",
		     std::abs(pos.x - expectedX) < 1.0 && std::abs(pos.y - expectedY) < 1.0,
		     QStringLiteral("%1,%2 expected %3,%4")
			     .arg(pos.x, 0, 'f', 1)
			     .arg(pos.y, 0, 'f', 1)
			     .arg(expectedX, 0, 'f', 1)
			     .arg(expectedY, 0, 'f', 1));

	/* Drive the real editor exactly like the properties panel does. */
	MixishTitleEditor editor(OBSSource(obs_scene_get_source(scene.Get())), OBSSource(source.Get()));
	/* Combo boxes and spin boxes own a QLineEdit of their own, so keep only
	 * the two text fields that sit directly on the form. */
	QList<QLineEdit *> lineEdits;
	for (QLineEdit *edit : editor.findChildren<QLineEdit *>()) {
		if (!qobject_cast<QComboBox *>(edit->parentWidget()) &&
		    !qobject_cast<QSpinBox *>(edit->parentWidget()))
			lineEdits.append(edit);
	}
	const auto combos = editor.findChildren<QComboBox *>();
	const auto spins = editor.findChildren<QSpinBox *>();

	report.check("editorHeadlineField", lineEdits.size() == 2, QString::number(lineEdits.size()));
	report.check("editorComboCount", combos.size() == 2, QString::number(combos.size()));
	report.check("editorSpinCount", spins.size() == 3, QString::number(spins.size()));
	if (lineEdits.size() != 2 || combos.size() < 1 || spins.size() != 3) {
		quit();
		return;
	}

	report.check("editorLoadsDefaults", lineEdits[0]->text() == QStringLiteral("Headline"),
		     lineEdits[0]->text());
	report.check("editorLoadsSize", spins[0]->value() == 96, QString::number(spins[0]->value()));
	report.check("editorLoadsLayout", combos[0]->currentData().toString() ==
						  QStringLiteral("lower_third"),
		     combos[0]->currentData().toString());

	struct Case {
		const char *layout;
		const char *headline;
		const char *subline;
		int size;
		int color;
	};

	/* Long Thai without spaces and the largest size are the worst cases the
	 * auto-fit loop can hit; ticker forces a single line. */
	const Case cases[] = {
		{"lower_third", "สมชาย ใจดี — ผู้ประกาศข่าว", "Live from Bangkok", 96, 0xFFFFFF},
		{"lower_third",
		 "สวัสดีครับ วันนี้เรามีข่าวสำคัญเกี่ยวกับการถ่ายทอดสด และการทำงานของทีมงานทั้งหมดในสตูดิโอ",
		 "Thai without spaces wraps anywhere", 400, 0xFFD400},
		{"fullscreen", "BREAKING",
		 "A very long English headline that has to wrap inside the full screen box", 240,
		 0x81FF00},
		{"ticker", "ข่าวด่วน: ระบบถ่ายทอดสดพร้อมใช้งานแล้ว", "Ticker stays on one line", 120,
		 0xFFFFFF},
	};
	const int caseCount = int(sizeof(cases) / sizeof(cases[0]));
	const Case &last = cases[caseCount - 1];

	std::vector<double> samples;
	bool invoked = true;
	for (int iteration = 0; iteration < 60; ++iteration) {
		const Case &c = cases[iteration % caseCount];

		lineEdits[0]->setText(QString::fromUtf8(c.headline));
		lineEdits[1]->setText(QString::fromUtf8(c.subline));
		combos[0]->setCurrentIndex(combos[0]->findData(QString::fromLatin1(c.layout)));
		spins[0]->setValue(c.size);
		spins[1]->setValue(iteration % 2 ? 30 : 0);
		spins[2]->setValue(iteration % 3 == 0 ? 0 : 70);

		report.line(QStringLiteral("BEGIN idx=%1 layout=%2 size=%3")
				    .arg(iteration)
				    .arg(QString::fromLatin1(c.layout))
				    .arg(c.size));

		QElapsedTimer timer;
		timer.start();
		invoked = QMetaObject::invokeMethod(&editor, "ApplyLive") && invoked;
		const double ms = timer.nsecsElapsed() / 1000000.0;
		samples.push_back(ms);

		report.line(QStringLiteral("LATENCY idx=%1 layout=%2 size=%3 ms=%4")
				    .arg(iteration)
				    .arg(QString::fromLatin1(c.layout))
				    .arg(c.size)
				    .arg(ms, 0, 'f', 3));
		Pump(3);
	}

	report.check("applyLiveInvoked", invoked);

	std::vector<double> sorted = samples;
	std::sort(sorted.begin(), sorted.end());
	auto percentile = [&sorted](double p) {
		const size_t index = size_t(std::ceil(p * sorted.size())) - 1;
		return sorted[std::min(index, sorted.size() - 1)];
	};
	report.line(QStringLiteral("SUMMARY count=%1 min=%2 p50=%3 p95=%4 max=%5")
			    .arg(sorted.size())
			    .arg(sorted.front(), 0, 'f', 3)
			    .arg(percentile(0.50), 0, 'f', 3)
			    .arg(percentile(0.95), 0, 'f', 3)
			    .arg(sorted.back(), 0, 'f', 3));
	report.check("latencyP95Under100ms", percentile(0.95) < 100.0,
		     QStringLiteral("%1 ms").arg(percentile(0.95), 0, 'f', 3));
	report.check("latencyMaxUnder250ms", sorted.back() < 250.0,
		     QStringLiteral("%1 ms").arg(sorted.back(), 0, 'f', 3));

	/* What the last edit actually wrote to the text source. */
	OBSDataAutoRelease live = obs_source_get_settings(source);
	const QString text = QString::fromUtf8(obs_data_get_string(live, "text"));
	report.check("textApplied", text.contains(QString::fromUtf8(last.headline)),
		     text.left(40));
	report.check("tickerSingleLine", !text.contains('\n'), text.left(40));
	report.check("colorSwapped", obs_data_get_int(live, "color") == ObsColor(last.color),
		     QString::number(obs_data_get_int(live, "color"), 16));
	report.check("extentsSet",
		     obs_data_get_int(live, "extents_cx") > 0 && obs_data_get_int(live, "extents_cy") > 0,
		     QStringLiteral("%1x%2").arg(obs_data_get_int(live, "extents_cx")).arg(
			     obs_data_get_int(live, "extents_cy")));

	OBSDataAutoRelease font = obs_data_get_obj(live, "font");
	const QString face = QString::fromUtf8(obs_data_get_string(font, "face"));
	const int fitted = int(obs_data_get_int(font, "size"));
	report.check("fontFace", !face.isEmpty(), face);
	report.check("fontFitted", fitted > 0 && fitted <= int(last.size * height / 1080.0),
		     QStringLiteral("%1 of %2").arg(fitted).arg(int(last.size * height / 1080.0)));

	/* Cancel must bring the editor back to what it opened with. */
	lineEdits[0]->setText(QStringLiteral("Discarded headline"));
	spins[0]->setValue(320);
	QMetaObject::invokeMethod(&editor, "ApplyLive");
	editor.RestoreSnapshot();
	{
		OBSDataAutoRelease priv = obs_source_get_private_settings(source);
		const QString headline = QString::fromUtf8(obs_data_get_string(priv, "mixish_title_headline"));
		const int size = int(obs_data_get_int(priv, "mixish_title_size"));
		report.check("cancelRestoresPrivate", headline == QStringLiteral("Headline") && size == 96,
			     QStringLiteral("%1/%2").arg(headline).arg(size));
	}
	report.check("cancelRestoresWidgets",
		     lineEdits[0]->text() == QStringLiteral("Headline") && spins[0]->value() == 96,
		     QStringLiteral("%1/%2").arg(lineEdits[0]->text()).arg(spins[0]->value()));

	/* Restore Defaults must put every field back as well. */
	lineEdits[0]->setText(QStringLiteral("Changed again"));
	spins[0]->setValue(400);
	combos[0]->setCurrentIndex(combos[0]->findData(QStringLiteral("ticker")));
	QMetaObject::invokeMethod(&editor, "ApplyLive");
	editor.ResetToDefaults();
	{
		OBSDataAutoRelease priv = obs_source_get_private_settings(source);
		OBSDataAutoRelease liveDefault = obs_source_get_settings(source);
		const QString headline = QString::fromUtf8(obs_data_get_string(priv, "mixish_title_headline"));
		const QString layout = QString::fromUtf8(obs_data_get_string(priv, "mixish_title_layout"));
		const int size = int(obs_data_get_int(priv, "mixish_title_size"));
		const int color = int(obs_data_get_int(liveDefault, "color"));
		report.check("resetPrivate", headline == QStringLiteral("Headline") &&
						      layout == QStringLiteral("lower_third") &&
						      size == 96,
			     QStringLiteral("%1/%2/%3").arg(headline, layout).arg(size));
		report.check("resetReapplied", color == ObsColor(0xFFFFFF),
			     QString::number(color, 16));
	}

	/* The geometry has to move back with the layout. */
	obs_sceneitem_t *resetItem = obs_scene_find_source(scene.Get(), kSourceName);
	if (resetItem) {
		vec2 resetPos = {};
		obs_sceneitem_get_pos(resetItem, &resetPos);
		report.check("resetLayoutPosition",
			     std::abs(resetPos.x - expectedX) < 1.0 &&
				     std::abs(resetPos.y - expectedY) < 1.0,
			     QStringLiteral("%1,%2").arg(resetPos.x, 0, 'f', 1).arg(resetPos.y, 0, 'f', 1));
	}

	quit();
}

} // namespace

void MixishTitleSelfTest::MaybeRun(MixishSwitcher *switcher)
{
	/* The frontend can load more than one collection in a session, so run
	 * once even if the loading event fires again. */
	static bool alreadyRan = false;

	const QByteArray path = qgetenv("MIXISH_TITLE_SELFTEST");
	if (alreadyRan || path.isEmpty() || !switcher)
		return;

	alreadyRan = true;
	Run(switcher, QString::fromLocal8Bit(path));
}
