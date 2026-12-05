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

#include "MixishBottomBar.hpp"
#include "MixishInputBar.hpp"
#include "MixishReplayController.hpp"
#include "MixishSwitcher.hpp"
#include "MixishTheme.hpp"

#include <obs-frontend-api.h>

#include <QAction>
#include <QDesktopServices>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QUrl>

#include "moc_MixishBottomBar.cpp"

#include <algorithm>

/* OBS's theme gives a bare QPushButton its own vertical margins, which push the
 * button a few pixels below the rest of the bar. A fixed-height wrapper row puts
 * it on the same line as the welded Record/Stream groups. */
static QFrame *MakeButtonRow(QWidget *parent, QPushButton *button)
{
	button->setFixedHeight(MixishTheme::ControlHeight);
	MixishTheme::Repolish(button);

	auto *row = new QFrame(parent);
	row->setFixedHeight(MixishTheme::ControlHeight);

	auto *rowLayout = new QHBoxLayout(row);
	rowLayout->setContentsMargins(0, 0, 0, 0);
	rowLayout->setSpacing(0);
	rowLayout->addWidget(button, 0, Qt::AlignVCenter);

	return row;
}

/* Welds a text button and a trailing icon segment into one split control, so
 * Record and Stream read as a single button with a gear, the same shape as the
 * Add Input button with its dropdown. */
static QFrame *MakeSplitGroup(QWidget *parent, QPushButton *button, QToolButton *segment)
{
	button->setProperty("mixishSplit", "start");
	segment->setProperty("mixishSplit", "end");

	/* Both halves are pinned to the group's exact height, so the gear segment
	 * cannot float a few pixels above the text button. */
	button->setFixedHeight(MixishTheme::ControlHeight);
	segment->setFixedSize(MixishTheme::ControlHeight, MixishTheme::ControlHeight);

	MixishTheme::Repolish(button);
	MixishTheme::Repolish(segment);

	auto *group = new QFrame(parent);
	group->setProperty("mixishSplit", "group");
	group->setFixedHeight(MixishTheme::ControlHeight);
	MixishTheme::Repolish(group);

	auto *groupLayout = new QHBoxLayout(group);
	groupLayout->setContentsMargins(0, 0, 0, 0);
	groupLayout->setSpacing(0);
	groupLayout->addWidget(button, 0, Qt::AlignVCenter);
	groupLayout->addWidget(segment, 0, Qt::AlignVCenter);

	return group;
}

MixishBottomBar::MixishBottomBar(MixishSwitcher *switcher_, QWidget *parent)
	: QFrame(parent), switcher(switcher_)
{
	setObjectName(QStringLiteral("mixishBottomBar"));
	setFixedHeight(MixishTheme::BottomBarHeight);

	auto *layout = new QHBoxLayout(this);
	layout->setContentsMargins(MixishTheme::Space3, MixishTheme::Space1,
				   MixishTheme::Space3, MixishTheme::Space1);
	/* One gap width for the whole bar, so the buttons read as a single row. */
	layout->setSpacing(MixishTheme::Space4);

	addInputButton = new QToolButton(this);
	addInputButton->setObjectName(QStringLiteral("mixishAddInputButton"));
	MixishTheme::SetVariant(addInputButton, "secondary");
	addInputButton->setText(tr("Add Input"));
	addInputButton->setPopupMode(QToolButton::MenuButtonPopup);
	addInputButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
	addInputButton->setFixedHeight(MixishTheme::ControlHeight);
	addInputButton->setMinimumWidth(120);
	addInputButton->setFocusPolicy(Qt::NoFocus);
	addInputButton->setToolTip(tr("Add a new input, or open the menu for a legacy scene"));

	addInputMenu = new QMenu(addInputButton);
	addInputMenu->addAction(tr("Add Input…"), this, [this]() { switcher->AddInput(); });
	addInputMenu->addAction(tr("Add Scene (legacy)"), this, [this]() { switcher->AddScene(); });
	addInputButton->setMenu(addInputMenu);
	connect(addInputButton, &QToolButton::clicked, this, [this]() { switcher->AddInput(); });
	layout->addWidget(addInputButton);

	layout->addStretch(1);

	/* PlayList opens the playlist manager panel that sits next to the audio
	 * mixer; it lives here so it is next to Record. */
	playlistButton = new QPushButton(tr("PlayList"), this);
	playlistButton->setObjectName(QStringLiteral("mixishPlaylistButton"));
	MixishTheme::SetVariant(playlistButton, "secondary");
	playlistButton->setFixedHeight(MixishTheme::ControlHeight);
	playlistButton->setMinimumWidth(128);
	playlistButton->setFocusPolicy(Qt::NoFocus);
	playlistButton->setToolTip(tr("Show the playlist queue panel"));
	connect(playlistButton, &QPushButton::clicked, this, [this]() {
		if (switcher && switcher->GetInputBar())
			switcher->GetInputBar()->ShowPlaylistManager();
	});
	layout->addWidget(MakeButtonRow(this, playlistButton));

	/* Instant replay: the main button saves the last buffer length as a
	 * file, the gear menu starts/stops the buffer and sets its length. The
	 * buffer itself is OBS's replay output; see MixishReplayController. */
	replayButton = new QPushButton(tr("REPLAY"), this);
	replayButton->setObjectName(QStringLiteral("mixishReplayButton"));
	MixishTheme::SetVariant(replayButton, "secondary");
	replayButton->setFixedHeight(MixishTheme::ControlHeight);
	replayButton->setMinimumWidth(104);
	replayButton->setFocusPolicy(Qt::NoFocus);
	connect(replayButton, &QPushButton::clicked, this, [this]() {
		if (MixishReplayController *replay = switcher->GetReplay())
			replay->Save();
		Refresh();
	});

	replayMenu = new QMenu(this);

	replayToggleAction = replayMenu->addAction(tr("Start replay buffer"));
	connect(replayToggleAction, &QAction::triggered, this, [this]() {
		MixishReplayController *replay = switcher->GetReplay();
		if (!replay)
			return;
		if (replay->IsActive())
			replay->Stop();
		else
			replay->Start();
		Refresh();
	});

	replayMenu->addSeparator();
	QMenu *lengthMenu = replayMenu->addMenu(tr("Buffer length"));
	const int replayLengths[] = {15, 30, 60, 120};
	for (const int seconds : replayLengths) {
		QAction *lengthAction = lengthMenu->addAction(tr("%1 seconds").arg(seconds));
		lengthAction->setCheckable(true);
		lengthAction->setData(seconds);
		connect(lengthAction, &QAction::triggered, this, [this, seconds]() {
			if (MixishReplayController *replay = switcher->GetReplay())
				replay->SetLengthSeconds(seconds);
			Refresh();
		});
		replayLengthActions.push_back(lengthAction);
	}

	replayMenu->addSeparator();
	replayOpenFolderAction = replayMenu->addAction(tr("Open replay folder"));
	connect(replayOpenFolderAction, &QAction::triggered, this, [this]() {
		MixishReplayController *replay = switcher->GetReplay();
		if (!replay || !replay->HasLastFile())
			return;
		QDesktopServices::openUrl(
			QUrl::fromLocalFile(QFileInfo(replay->LastFile()).absolutePath()));
	});

	replayMenuButton = new QToolButton(this);
	replayMenuButton->setObjectName(QStringLiteral("mixishReplaySettings"));
	MixishTheme::SetVariant(replayMenuButton, "icon");
	replayMenuButton->setIcon(QIcon(QStringLiteral(":/res/images/cogs.svg")));
	replayMenuButton->setIconSize(QSize(16, 16));
	replayMenuButton->setPopupMode(QToolButton::InstantPopup);
	replayMenuButton->setMenu(replayMenu);
	replayMenuButton->setFixedSize(MixishTheme::ControlHeight, MixishTheme::ControlHeight);
	replayMenuButton->setFocusPolicy(Qt::NoFocus);
	replayMenuButton->setToolTip(tr("Replay buffer settings"));

	layout->addWidget(MakeSplitGroup(this, replayButton, replayMenuButton));

	/* Instant Replay is a preview in 0.0.4: the buffer save path works, but
	 * the automatic queue hand-off and the interactive checks are still
	 * missing, so the control carries a visible SOON badge. */
	replaySoonBadge = new QLabel(tr("SOON"), this);
	replaySoonBadge->setObjectName(QStringLiteral("mixishSoonBadge"));
	replaySoonBadge->setToolTip(
		tr("Instant Replay is a preview: saving works, automatic queue hand-off "
		   "arrives in a later build."));
	layout->addWidget(replaySoonBadge, 0, Qt::AlignVCenter);

	recordButton = new QPushButton(tr("Record"), this);
	recordButton->setObjectName(QStringLiteral("mixishRecordButton"));
	MixishTheme::SetVariant(recordButton, "secondary");
	recordButton->setFixedHeight(MixishTheme::ControlHeight);
	recordButton->setMinimumWidth(128);
	recordButton->setFocusPolicy(Qt::NoFocus);
	recordButton->setToolTip(tr("Start or stop recording"));
	connect(recordButton, &QPushButton::clicked, this, [this]() {
		if (obs_frontend_recording_active())
			obs_frontend_recording_stop();
		else
			obs_frontend_recording_start();
		Refresh();
	});

	recordSettingsButton = new QToolButton(this);
	recordSettingsButton->setObjectName(QStringLiteral("mixishRecordSettings"));
	MixishTheme::SetVariant(recordSettingsButton, "icon");
	recordSettingsButton->setIcon(QIcon(QStringLiteral(":/res/images/cogs.svg")));
	recordSettingsButton->setIconSize(QSize(16, 16));
	recordSettingsButton->setFixedSize(MixishTheme::ControlHeight, MixishTheme::ControlHeight);
	recordSettingsButton->setFocusPolicy(Qt::NoFocus);
	recordSettingsButton->setToolTip(tr("Recording settings"));
	connect(recordSettingsButton, &QToolButton::clicked, this,
		[this]() { switcher->OpenRecordingSettings(); });

	layout->addWidget(MakeSplitGroup(this, recordButton, recordSettingsButton));

	streamButton = new QPushButton(tr("Stream"), this);
	streamButton->setObjectName(QStringLiteral("mixishStreamButton"));
	MixishTheme::SetVariant(streamButton, "secondary");
	streamButton->setFixedHeight(MixishTheme::ControlHeight);
	streamButton->setMinimumWidth(128);
	streamButton->setFocusPolicy(Qt::NoFocus);
	streamButton->setToolTip(tr("Start or stop streaming"));
	connect(streamButton, &QPushButton::clicked, this, [this]() {
		if (obs_frontend_streaming_active())
			obs_frontend_streaming_stop();
		else
			obs_frontend_streaming_start();
		Refresh();
	});

	streamSettingsButton = new QToolButton(this);
	streamSettingsButton->setObjectName(QStringLiteral("mixishStreamSettings"));
	MixishTheme::SetVariant(streamSettingsButton, "icon");
	streamSettingsButton->setIcon(QIcon(QStringLiteral(":/res/images/cogs.svg")));
	streamSettingsButton->setIconSize(QSize(16, 16));
	streamSettingsButton->setFixedSize(MixishTheme::ControlHeight, MixishTheme::ControlHeight);
	streamSettingsButton->setFocusPolicy(Qt::NoFocus);
	streamSettingsButton->setToolTip(tr("Streaming settings"));
	connect(streamSettingsButton, &QToolButton::clicked, this,
		[this]() { switcher->OpenStreamingSettings(); });

	layout->addWidget(MakeSplitGroup(this, streamButton, streamSettingsButton));

	stateTimer = new QTimer(this);
	stateTimer->setInterval(500);
	connect(stateTimer, &QTimer::timeout, this, &MixishBottomBar::Refresh);
	stateTimer->start();

	MixishTheme::Apply(this);

	Refresh();
}

QString MixishBottomBar::FormatDuration(qint64 ms)
{
	const qint64 totalSeconds = std::max<qint64>(0, ms / 1000);
	const qint64 hours = totalSeconds / 3600;
	const qint64 minutes = (totalSeconds / 60) % 60;
	const qint64 seconds = totalSeconds % 60;

	return QStringLiteral("%1:%2:%3")
		.arg(hours, 2, 10, QLatin1Char('0'))
		.arg(minutes, 2, 10, QLatin1Char('0'))
		.arg(seconds, 2, 10, QLatin1Char('0'));
}

void MixishBottomBar::Refresh()
{
	const bool recording = obs_frontend_recording_active();
	if (recording && !recordClock.isValid())
		recordClock.start();
	if (!recording)
		recordClock.invalidate();
	recordActive = recording;

	const bool streaming = obs_frontend_streaming_active();
	if (streaming && !streamClock.isValid())
		streamClock.start();
	if (!streaming)
		streamClock.invalidate();
	streamActive = streaming;

	if (recordButton) {
		recordButton->setText(recording ? tr("REC  %1").arg(FormatDuration(recordClock.elapsed()))
						: tr("Record"));
		MixishTheme::SetState(recordButton, recording ? "onAir" : "idle");
	}

	if (streamButton) {
		streamButton->setText(streaming ? tr("LIVE  %1").arg(FormatDuration(streamClock.elapsed()))
						: tr("Stream"));
		MixishTheme::SetState(streamButton, streaming ? "onAir" : "idle");
	}

	RefreshReplay();
}

void MixishBottomBar::RefreshReplay()
{
	MixishReplayController *replay = switcher ? switcher->GetReplay() : nullptr;
	if (!replay)
		return;

	const bool active = replay->IsActive();
	const bool saving = replay->IsSaving();

	if (replayButton) {
		replayButton->setText(saving ? tr("SAVING…") : tr("REPLAY"));
		replayButton->setEnabled(active && replay->IsAvailable() && !saving);
		MixishTheme::SetState(replayButton, active ? "selected" : "idle");
		replayButton->setToolTip(
			active ? tr("Save the last %1 seconds as a replay file").arg(replay->LengthSeconds())
			       : tr("Start the replay buffer to save replays"));
	}

	if (replayToggleAction) {
		replayToggleAction->setText(active ? tr("Stop replay buffer")
						   : tr("Start replay buffer"));
		replayToggleAction->setEnabled(replay->IsAvailable() || active);
	}

	for (QAction *action : replayLengthActions) {
		if (action)
			action->setChecked(action->data().toInt() == replay->LengthSeconds());
	}

	if (replayOpenFolderAction)
		replayOpenFolderAction->setEnabled(replay->HasLastFile());
}
