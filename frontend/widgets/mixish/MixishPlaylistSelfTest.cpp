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

#include "MixishPlaylistSelfTest.hpp"
#include "MixishPlaylistController.hpp"
#include "MixishPlaylistManager.hpp"
#include "MixishPlaylistPanel.hpp"
#include "MixishSwitcher.hpp"

#include <obs-frontend-api.h>
#include <obs.hpp>

#include <widgets/OBSBasic.hpp>

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QListWidget>
#include <QPushButton>
#include <QString>
#include <QTextStream>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int kItemCount = 4;
constexpr int kLatencySamples = 60;

/* Let the UI timers and the save timer run while the test waits. */
void Pump(int ms)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < ms) {
		QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
		QThread::msleep(1);
	}
}

/* A short silent PCM file: enough for ffmpeg_source to open it as a real
 * playlist item, without shipping any media with the repository. */
QString WriteSilence(const QDir &dir, const QString &name)
{
	const QString path = dir.filePath(name);
	QFile file(path);
	if (!file.open(QIODevice::WriteOnly))
		return QString();

	const quint32 rate = 8000;
	const quint16 channels = 1;
	const quint16 bits = 16;
	const quint32 bytes = rate / 2 * channels * bits / 8;

	QDataStream out(&file);
	out.setByteOrder(QDataStream::LittleEndian);
	file.write("RIFF", 4);
	out << quint32(36 + bytes);
	file.write("WAVEfmt ", 8);
	out << quint32(16) << quint16(1) << channels << rate << (rate * channels * bits / 8)
	    << quint16(channels * bits / 8) << bits;
	file.write("data", 4);
	out << bytes;
	file.write(QByteArray(int(bytes), '\0'));

	return path;
}

QStringList Names(MixishPlaylistController *controller)
{
	QStringList names;
	if (!controller)
		return names;

	for (const MixishPlaylistItem &item : controller->Items())
		names << QFileInfo(item.path).fileName();
	return names;
}

QString Joined(const QStringList &names)
{
	return names.join(QStringLiteral(", "));
}

/* The old indexes that produce the wanted file order. */
QVector<int> OrderByName(const QVector<MixishPlaylistItem> &items, const QStringList &wanted)
{
	QVector<int> order;
	for (const QString &name : wanted) {
		int found = -1;
		for (int i = 0; i < items.size(); ++i) {
			if (!order.contains(i) && QFileInfo(items[i].path).fileName() == name) {
				found = i;
				break;
			}
		}
		if (found < 0)
			return QVector<int>();
		order.push_back(found);
	}
	return order;
}

QString MediaFile(MixishPlaylistController *controller)
{
	if (!controller)
		return QString();

	OBSDataAutoRelease settings = obs_source_get_settings(controller->MediaSource());
	return QFileInfo(QString::fromUtf8(obs_data_get_string(settings, "local_file")))
		.fileName();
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
		blog(LOG_INFO, "[Mixish] playlist self test: %s", ok ? "PASS" : "FAIL");
		/* Close the way the user does so OBS runs its normal shutdown. */
		if (window)
			QMetaObject::invokeMethod(window, "close", Qt::QueuedConnection);
		else
			qApp->quit();
	}
};

void Run(MixishSwitcher *switcher, const QString &path)
{
	Report report(path, switcher->GetMain());
	report.line(QStringLiteral("PLAYLIST SELFTEST"));

	auto finish = [&]() { report.finish(); };

	MixishPlaylistManager *manager = switcher->GetPlaylistManager();
	OBSBasic *main = switcher->GetMain();
	report.check("manager", manager != nullptr);
	if (!manager || !main) {
		finish();
		return;
	}

	QDir temp(QDir::tempPath() + QStringLiteral("/mixish_playlist_selftest"));
	temp.removeRecursively();
	if (!QDir().mkpath(temp.path())) {
		report.check("tempDir", false, temp.path());
		finish();
		return;
	}

	QStringList files;
	for (int i = 0; i < kItemCount; ++i) {
		const QString file = WriteSilence(temp, QStringLiteral("item%1.wav").arg(i));
		if (file.isEmpty()) {
			report.check("mediaFile", false, QString::number(i));
			finish();
			return;
		}
		files << file;
	}
	report.check("mediaFiles", files.size() == kItemCount);

	MixishPlaylistController *playlist = manager->CreatePlaylist(files);
	report.check("created", playlist != nullptr);
	if (!playlist) {
		finish();
		return;
	}

	const QStringList initial = {QStringLiteral("item0.wav"), QStringLiteral("item1.wav"),
				     QStringLiteral("item2.wav"), QStringLiteral("item3.wav")};
	report.line(QStringLiteral("SETUP order=%1").arg(Joined(Names(playlist))));
	report.check("initialOrder", Names(playlist) == initial, Joined(Names(playlist)));
	report.check("initialCurrent", playlist->CurrentIndex() == 0,
		     QString::number(playlist->CurrentIndex()));

	/* The real panel drives the list the user sees. */
	MixishPlaylistPanel panel(switcher);
	panel.SetController(playlist);
	panel.Refresh();

	MixishQueueList *list = panel.findChild<MixishQueueList *>(QStringLiteral("mixishPlaylistList"));
	auto *clearButton =
		panel.findChild<QPushButton *>(QStringLiteral("mixishPlaylistClear"));
	report.check("queueList", list != nullptr);
	report.check("clearButton", clearButton != nullptr);
	if (!list) {
		finish();
		return;
	}
	report.check("listRows", list->count() == kItemCount, QString::number(list->count()));
	report.check("dragEnabled", list->dragEnabled() && list->acceptDrops() &&
					    list->showDropIndicator() &&
					    list->dragDropMode() == QAbstractItemView::DragDrop &&
					    list->defaultDropAction() == Qt::MoveAction);

	/* Status column: playing and next are visible in the row text. */
	const QString playingText = list->item(0) ? list->item(0)->text() : QString();
	const QString nextText = list->item(1) ? list->item(1)->text() : QString();
	report.line(QStringLiteral("ROW playing=\"%1\"").arg(playingText));
	report.line(QStringLiteral("ROW next=\"%1\"").arg(nextText));
	report.check("rowPlaying", playingText.contains(QStringLiteral("PLAYING")) &&
					   playingText.startsWith(QStringLiteral("▶")),
		     playingText);
	report.check("rowNext", nextText.contains(QStringLiteral("NEXT")) &&
					 nextText.startsWith(QStringLiteral("▷")),
		     nextText);
	report.check("clearEnabled", clearButton && clearButton->isEnabled());

	/* Same maths the drop handler uses: drag the last row to the top. */
	QVector<int> order = list->OrderForRows({kItemCount - 1}, 0);
	const QVector<int> expectedDrop = {3, 0, 1, 2};
	report.check("dropOrder", order == expectedDrop);

	playlist->ReorderItems(order);
	panel.Refresh();
	const QStringList afterDrop = {QStringLiteral("item3.wav"), QStringLiteral("item0.wav"),
				       QStringLiteral("item1.wav"), QStringLiteral("item2.wav")};
	report.check("dropApplied", Names(playlist) == afterDrop, Joined(Names(playlist)));
	report.check("dropCurrentFollows", playlist->CurrentIndex() == 1,
		     QString::number(playlist->CurrentIndex()));
	report.check("dropRebuiltList",
		     list->count() == kItemCount && list->item(0) &&
			     list->item(0)->text().contains(QStringLiteral("item3.wav")) &&
			     list->item(0)->data(Qt::UserRole).toInt() == 0);

	/* The rebuilt list is numbered by row again, so dragging rows 0 and 2
	 * to the end keeps the rows in between first. */
	order = list->OrderForRows({0, 2}, kItemCount);
	const QVector<int> expectedMulti = {1, 3, 0, 2};
	report.check("multiDropOrder", order == expectedMulti);
	playlist->ReorderItems(order);
	panel.Refresh();
	const QStringList afterMulti = {QStringLiteral("item0.wav"), QStringLiteral("item2.wav"),
					QStringLiteral("item3.wav"), QStringLiteral("item1.wav")};
	report.check("multiDropApplied", Names(playlist) == afterMulti, Joined(Names(playlist)));

	/* Playback follows the file, not the position. */
	playlist->PlayIndex(playlist->CurrentIndex(), true);
	Pump(400);
	const QString playingFile = MediaFile(playlist);
	const QString playingItem = playlist->CurrentIndex() >= 0
					    ? QFileInfo(playlist->Items()[playlist->CurrentIndex()].path)
						      .fileName()
					    : QString();
	report.line(QStringLiteral("PLAYING file=%1 item=%2").arg(playingFile, playingItem));
	report.check("playingBeforeReorder", !playingFile.isEmpty() && playingFile == playingItem);

	const QVector<int> reversed = {3, 2, 1, 0};
	playlist->ReorderItems(reversed);
	panel.Refresh();
	report.check("reorderKeepsFile", MediaFile(playlist) == playingFile,
		     QStringLiteral("%1 -> %2").arg(playingFile, MediaFile(playlist)));
	report.check("reorderKeepsItem",
		     playlist->CurrentIndex() >= 0 &&
			     QFileInfo(playlist->Items()[playlist->CurrentIndex()].path).fileName() ==
				     playingFile,
		     QString::number(playlist->CurrentIndex()));

	/* Bad drops are rejected instead of duplicating or losing items. */
	const QStringList beforeBad = Names(playlist);
	const int currentBeforeBad = playlist->CurrentIndex();
	playlist->ReorderItems({0, 1, 2});
	playlist->ReorderItems({0, 0, 1, 2});
	playlist->ReorderItems({0, 1, 2, 9});
	report.check("rejectBadOrder", Names(playlist) == beforeBad &&
					       playlist->CurrentIndex() == currentBeforeBad,
		     Joined(Names(playlist)));

	/* Live reorder latency through the visible list. */
	std::vector<double> samples;
	for (int iteration = 0; iteration < kLatencySamples; ++iteration) {
		QElapsedTimer timer;
		timer.start();
		playlist->ReorderItems(reversed);
		panel.Refresh();
		samples.push_back(timer.nsecsElapsed() / 1000000.0);
	}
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

	/* Leave a known order behind so the saved collection can be checked. */
	const QStringList finalOrder = {QStringLiteral("item3.wav"), QStringLiteral("item0.wav"),
					QStringLiteral("item1.wav"), QStringLiteral("item2.wav")};
	const QVector<int> finalPermutation = OrderByName(playlist->Items(), finalOrder);
	report.check("finalPermutation", finalOrder.size() == finalPermutation.size());
	if (finalPermutation.size() == finalOrder.size()) {
		playlist->ReorderItems(finalPermutation);
		panel.Refresh();
	}
	report.check("finalOrder", Names(playlist) == finalOrder, Joined(Names(playlist)));
	report.check("finalCurrent", playlist->CurrentIndex() == 1,
		     QString::number(playlist->CurrentIndex()));

	/* QueueEdited schedules a save. Let the timer run so the collection is
	 * written before closing; the runner then checks the queue order and
	 * current index inside the saved scene collection file. */
	Pump(1500);
	report.line(QStringLiteral("NOTE persistence=collectionFile"));

	/* Clear Queue empties the queue and stops the item. */
	MixishPlaylistController *second =
		manager->CreatePlaylist({files[0], files[1]});
	report.check("secondCreated", second != nullptr);
	if (second) {
		second->PlayIndex(0, true);
		Pump(300);
		panel.SetController(second);
		panel.Refresh();
		report.check("secondRows", list->count() == 2, QString::number(list->count()));
		report.check("secondClearEnabled", clearButton && clearButton->isEnabled());

		second->ClearItems();
		Pump(300);
		panel.Refresh();
		report.check("clearedItems", second->Items().isEmpty(),
			     QString::number(second->Items().size()));
		report.check("clearedCurrent", second->CurrentIndex() == -1,
			     QString::number(second->CurrentIndex()));
		report.check("clearedList", list->count() == 1 && list->item(0) &&
						    !(list->item(0)->flags() & Qt::ItemIsSelectable));
		report.check("clearedButtonDisabled", clearButton && !clearButton->isEnabled());
		report.check("clearedStopped",
			     second->MediaSource() &&
				     obs_source_media_get_state(second->MediaSource()) !=
					     OBS_MEDIA_STATE_PLAYING);
	}

	report.line(QStringLiteral("NOTE clearConfirm=manual dragEvent=qt"));

	finish();
}

} // namespace

void MixishPlaylistSelfTest::MaybeRun(MixishSwitcher *switcher)
{
	static bool alreadyRan = false;

	const QByteArray path = qgetenv("MIXISH_PLAYLIST_SELFTEST");
	if (alreadyRan || path.isEmpty() || !switcher)
		return;

	alreadyRan = true;
	Run(switcher, QString::fromLocal8Bit(path));
}
