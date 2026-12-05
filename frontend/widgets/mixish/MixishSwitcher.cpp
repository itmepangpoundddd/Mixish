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

#include "MixishAddInputController.hpp"
#include "MixishRecordingSettings.hpp"
#include "MixishStreamingSettings.hpp"
#include "MixishSwitcher.hpp"
#include "MixishPlaylistSelfTest.hpp"
#include "MixishTitleSelfTest.hpp"
#include "MixishTheme.hpp"
#include "MixishInputTile.hpp"
#include "MixishPlaylistManager.hpp"
#include "MixishReplayController.hpp"
#include "MixishMediaTransport.hpp"
#include "MixishTopBar.hpp"
#include "MixishTransitionPanel.hpp"
#include "MixishVideoControls.hpp"

#include <dialogs/OBSBasicSourceSelect.hpp>
#include <widgets/OBSBasic.hpp>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBoxLayout>
#include <QColor>
#include <QCursor>
#include <QDockWidget>
#include <QFrame>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include "moc_MixishSwitcher.cpp"

#include <algorithm>
#include <vector>

MixishSwitcher::MixishSwitcher(OBSBasic *main_) : QObject(main_), main(main_)
{
	setObjectName(QStringLiteral("mixishSwitcher"));

	CreateLayoutMenu();

	/* Overlay stages must exist before the transition column builds its
	 * overlay strip. */
	overlayController = new MixishOverlayController(this, main);
	connect(overlayController, &MixishOverlayController::ChannelsChanged, this,
		&MixishSwitcher::OverlaysChanged);
	/* Overlay ON/OFF changes what is on air, so AFV has to follow it in the
	 * same UI turn instead of on the next Sync tick. */
	connect(overlayController, &MixishOverlayController::ChannelsChanged, this,
		&MixishSwitcher::ApplyAFV);

	playlistManager = new MixishPlaylistManager(this, main);

	CreatePlaceholders();

	topBar = new MixishTopBar(this, main, main);
	main->addToolBar(Qt::TopToolBarArea, topBar);
	topBar->hide();

	main->setWindowIcon(QIcon(QStringLiteral(":/res/images/mixish-icon.svg")));
	QApplication::setWindowIcon(QIcon(QStringLiteral(":/res/images/mixish-icon.svg")));

	connect(main, &OBSBasic::PreviewProgramModeChanged, this, &MixishSwitcher::OnPreviewProgramModeChanged);

	auto reapplyLayout = [this](bool) {
		QTimer::singleShot(0, this, [this]() {
			if (mixishMode)
				SetMixishLayout(true, false);
		});
	};

	connect(main->ui->resetDocks, &QAction::triggered, this, reapplyLayout);
	connect(main->ui->resetUI, &QAction::triggered, this, reapplyLayout);

	syncTimer = new QTimer(this);
	syncTimer->setInterval(200);
	connect(syncTimer, &QTimer::timeout, this, &MixishSwitcher::Sync);
	syncTimer->start();

	obs_frontend_add_event_callback(&MixishSwitcher::FrontendEvent, this);
}

MixishSwitcher::~MixishSwitcher()
{
	obs_frontend_remove_event_callback(&MixishSwitcher::FrontendEvent, this);

	ReleaseMediaHolds();
	UnhookSceneItemSignals();

	if (playlistManager)
		playlistManager->PrepareForShutdown();
}

MixishPlaylistManager *MixishSwitcher::GetPlaylistManager() const
{
	return playlistManager;
}

void MixishSwitcher::FrontendEvent(enum obs_frontend_event event, void *data)
{
	auto *self = static_cast<MixishSwitcher *>(data);
	if (!self)
		return;

	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		QMetaObject::invokeMethod(self, &MixishSwitcher::InitializeAfterLoad,
					  Qt::QueuedConnection);
		/* Headless Title check used by tools/mixish_title. It does
		 * nothing unless MIXISH_TITLE_SELFTEST names a report file. */
		QTimer::singleShot(4000, self, [self]() { MixishTitleSelfTest::MaybeRun(self); });
		/* Playlist queue check used by tools/mixish_playlist. It does
		 * nothing unless MIXISH_PLAYLIST_SELFTEST names a report file. */
		QTimer::singleShot(6000, self,
				   [self]() { MixishPlaylistSelfTest::MaybeRun(self); });
		break;

	case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
		/* Emitted just before OBS clears the scene collection at exit.
		 * Release every libobs object we own here so the collection can
		 * be torn down without any references from the overlay stages. */
		if (QThread::currentThread() == self->thread()) {
			self->PrepareForShutdown();
		} else {
			QMetaObject::invokeMethod(self, &MixishSwitcher::PrepareForShutdown,
						  Qt::BlockingQueuedConnection);
		}
		break;

	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		/* OBS destroys the old collection right after this event, so the
		 * overlay stages and tiles must let go of their sources now. The
		 * event is emitted from the UI thread; only fall back to a
		 * blocking call if that ever changes. */
		if (QThread::currentThread() == self->thread()) {
			self->PrepareForSceneCollectionChange();
		} else {
			QMetaObject::invokeMethod(self, &MixishSwitcher::PrepareForSceneCollectionChange,
						  Qt::BlockingQueuedConnection);
		}
		break;

	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		QMetaObject::invokeMethod(self, &MixishSwitcher::OnSceneCollectionLoaded,
					  Qt::QueuedConnection);
		break;

	case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		/* Audio follows the Program picture immediately, so a cut or a
		 * finished fade mutes within one UI turn instead of waiting for
		 * the 200 ms Sync tick. */
		QMetaObject::invokeMethod(
			self, [self]() { self->ApplyAFV(); }, Qt::QueuedConnection);
		break;

	default:
		break;
	}
}

void MixishSwitcher::PrepareForShutdown()
{
	if (shuttingDown)
		return;
	shuttingDown = true;

	ReleaseMediaHolds();
	UnhookSceneItemSignals();

	/* Drop tile references and tear the overlay stages down while libobs is
	 * still fully alive. ClearSceneData runs right after this event. */

	if (playlistManager)
		playlistManager->PrepareForShutdown();

	if (inputBar) {
		inputBar->PrepareForSceneCollectionChange();
		/* The video transport holds a strong reference to the media
		 * source it is bound to. Release it here so it cannot keep a
		 * source alive past ClearSceneData. */
		inputBar->ClearOBSRefs();
	}
	if (overlayController)
		overlayController->Shutdown();

	if (syncTimer)
		syncTimer->stop();
}

void MixishSwitcher::PrepareForSceneCollectionChange()
{
	if (shuttingDown)
		return;

	collectionClearing = true;

	ReleaseMediaHolds();
	UnhookSceneItemSignals();

	/* Source objects are destroyed with the old collection; AFV state is
	 * reloaded from each source's saved private settings. */
	afvStates.clear();
	afvOnAir.clear();
	afvMutedUuids.clear();


	if (playlistManager)
		playlistManager->PrepareForSceneCollectionChange();

	if (inputBar) {
		inputBar->PrepareForSceneCollectionChange();
		/* Release the transport's source binding while libobs is still
		 * alive; Rebuild() rebinds it after the next collection loads. */
		inputBar->ClearOBSRefs();
	}
	if (overlayController)
		overlayController->PrepareForSceneCollectionChange();
}

void MixishSwitcher::OnSceneCollectionLoaded()
{
	collectionClearing = false;

	if (overlayController)
		overlayController->OnSceneCollectionLoaded();
	if (inputBar)
		inputBar->OnSceneCollectionLoaded();
	if (playlistManager)
		playlistManager->OnSceneCollectionLoaded();

	RefreshOverlayUI();
}

void MixishSwitcher::CreateLayoutMenu()
{
	QMenu *layoutMenu = main->ui->viewMenu->addMenu(tr("Layout"));
	layoutMenu->setObjectName(QStringLiteral("mixishLayoutMenu"));

	auto *group = new QActionGroup(this);
	group->setExclusive(true);

	mixishLayoutAction = layoutMenu->addAction(tr("Mixish Switcher Layout"));
	mixishLayoutAction->setCheckable(true);
	mixishLayoutAction->setToolTip(tr("Preview/Program monitors with a transition column and input tiles"));

	classicLayoutAction = layoutMenu->addAction(tr("Classic Mixish Layout"));
	classicLayoutAction->setCheckable(true);
	classicLayoutAction->setToolTip(tr("Original dock layout, with all docks available"));

	group->addAction(mixishLayoutAction);
	group->addAction(classicLayoutAction);

	connect(mixishLayoutAction, &QAction::triggered, this, [this](bool) { SetMixishLayout(true); });
	connect(classicLayoutAction, &QAction::triggered, this, [this](bool) { SetMixishLayout(false); });
}

void MixishSwitcher::CreatePlaceholders()
{
	transitionPanel = new MixishTransitionPanel(this, main, main->ui->canvasEditor);
	transitionPanel->hide();

	inputBar = new MixishInputBar(this, main, main->ui->centralwidget);
	inputBar->setMinimumHeight(248);

	if (MixishVideoControls *video = inputBar->VideoControls()) {
		if (video->Transport())
			connect(video->Transport(), &MixishMediaTransport::playRequested, this,
				&MixishSwitcher::MarkUserPlayback);
	}

	/* Vertical splitter so the user can resize the monitor area against the
	 * input tile row, like a hardware switcher panel. */
	mainSplitter = new QSplitter(Qt::Vertical, main->ui->centralwidget);
	mainSplitter->setObjectName(QStringLiteral("mixishMainSplitter"));
	mainSplitter->setChildrenCollapsible(false);
	mainSplitter->setHandleWidth(6);
	MixishTheme::Apply(mainSplitter);

	main->ui->verticalLayout->removeWidget(main->ui->canvasEditor);
	mainSplitter->addWidget(main->ui->canvasEditor);
	mainSplitter->addWidget(inputBar);
	mainSplitter->setStretchFactor(0, 1);
	mainSplitter->setStretchFactor(1, 0);
	main->ui->verticalLayout->insertWidget(0, mainSplitter);

	splitterSaveTimer = new QTimer(this);
	splitterSaveTimer->setSingleShot(true);
	splitterSaveTimer->setInterval(300);
	connect(splitterSaveTimer, &QTimer::timeout, this, &MixishSwitcher::SaveSplitterState);
	connect(mainSplitter, &QSplitter::splitterMoved, this, [this](int, int) {
		if (splitterSaveTimer)
			splitterSaveTimer->start();
	});

	inputBar->hide();

	/* Instant replay owns the OBS replay buffer output and the last saved
	 * file path; the bottom bar only shows its state. */
	replayController = new MixishReplayController(this, main);

	/* Bottom control bar: Overlay panel access and the audio mixer toggle.
	 * The remaining switcher controls join this bar in a later step. */
	bottomBar = new MixishBottomBar(this, main->ui->centralwidget);
	main->ui->verticalLayout->insertWidget(1, bottomBar);
	bottomBar->hide();
}

void MixishSwitcher::InitializeAfterLoad()
{
	if (initialized)
		return;
	initialized = true;

	config_t *config = App()->GetUserConfig();
	const bool hasSetting = config_has_user_value(config, "BasicWindow", "MixishLayout");
	const bool useMixish = hasSetting ? config_get_bool(config, "BasicWindow", "MixishLayout") : true;

	if (!useMixish) {
		/* OBS saves its dock state while the Mixish layout has the docks
		 * hidden. Restore a usable classic layout if they all came back
		 * hidden. */
		const bool anyMainDockVisible = main->ui->scenesDock->isVisible() ||
						 main->ui->sourcesDock->isVisible() ||
						 main->ui->transitionsDock->isVisible() ||
						 main->ui->mixerDock->isVisible() ||
						 (main->controlsDock && main->controlsDock->isVisible());
		if (!anyMainDockVisible)
			main->on_resetDocks_triggered(true);
	}

	SetMixishLayout(useMixish, false);
	RestoreSplitterState();

	if (inputBar)
		inputBar->RefreshAudioMixer();

	if (useMixish) {
		const QString fadeUuid = FadeTransitionUuid();
		if (!fadeUuid.isEmpty() && CurrentTransitionUuid() != fadeUuid)
			main->SetCurrentTransition(fadeUuid);
	}
}

void MixishSwitcher::OnPreviewProgramModeChanged(bool enabled)
{
	if (enabled) {
		QTimer::singleShot(0, this, [this]() {
			if (!mixishMode)
				return;
			SetTransitionColumnVisible(true);
			UpdateHeaders();
		});
	} else if (mixishMode) {
		/* The Program monitor only exists in Studio Mode. Fall back to the
		 * classic layout so OBS remains fully usable. */
		QTimer::singleShot(0, this, [this]() {
			if (mixishMode)
				SetMixishLayout(false);
		});
	}
}

void MixishSwitcher::Sync()
{
	if (shuttingDown)
		return;

	if (overlayController)
		overlayController->Sync();

	UpdateMediaActivity();
	ApplyAFV();

	if (!mixishMode)
		return;

	if (!main->IsPreviewProgramMode()) {
		SetMixishLayout(false);
		return;
	}

	main->ui->previewLayout->setDirection(QBoxLayout::LeftToRight);

	if (main->programWidget)
		SetTransitionColumnVisible(true);

	if (playlistManager) {
		OBSSource previewSource = main->GetCurrentSceneSource();
		OBSSource programSource = main->GetProgramSource();
		playlistManager->UpdateVisibility(previewSource.Get(), programSource.Get());
	}

	if (inputBar)
		inputBar->UpdateStates();

	UpdateHeaders();
}

void MixishSwitcher::SetMixishLayout(bool enabled, bool persist)
{
	if (enabled) {
		if (!main->IsPreviewProgramMode())
			main->SetPreviewProgramMode(true);

		if (!main->IsPreviewProgramMode()) {
			mixishMode = false;
			return;
		}

		if (!dockStateCaptured) {
			CaptureDockState();
			dockStateCaptured = true;
		}

		mixishMode = true;

		main->ui->previewLayout->setDirection(QBoxLayout::LeftToRight);

		if (main->ui->menubar)
			main->ui->menubar->hide();
		if (topBar) {
			main->addToolBar(Qt::TopToolBarArea, topBar);
			topBar->show();
		}

		main->ui->scenesDock->hide();
		main->ui->sourcesDock->hide();
		main->ui->transitionsDock->hide();
		main->ui->mixerDock->hide();
		if (main->controlsDock)
			main->controlsDock->hide();
		if (main->ui->contextContainer)
			main->ui->contextContainer->hide();

		SetTransitionColumnVisible(true);
		SetInputBarVisible(true);
		if (bottomBar)
			bottomBar->show();
		if (mainSplitter)
			RestoreSplitterState();
		UpdateHeaders();
	} else {
		mixishMode = false;

		if (topBar)
			topBar->hide();
		if (bottomBar)
			bottomBar->hide();
		if (main->ui->menubar)
			main->ui->menubar->show();

		SetTransitionColumnVisible(false);
		SetInputBarVisible(false);
		if (dockStateCaptured)
			ApplyDockState();
		ClearHeaderOverrides();
		main->ResetUI();
		main->UpdatePreviewProgramIndicators();
	}

	if (mixishLayoutAction) {
		QSignalBlocker block(mixishLayoutAction);
		mixishLayoutAction->setChecked(mixishMode);
	}
	if (classicLayoutAction) {
		QSignalBlocker block(classicLayoutAction);
		classicLayoutAction->setChecked(!mixishMode);
	}

	if (persist) {
		config_set_bool(App()->GetUserConfig(), "BasicWindow", "MixishLayout", mixishMode);
		config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	}
}

void MixishSwitcher::SetTransitionColumnVisible(bool visible)
{
	if (!main->programOptions || !main->programWidget) {
		if (transitionPanel)
			transitionPanel->hide();
		if (main->programOptions)
			main->programOptions->setVisible(!visible);
		return;
	}

	QBoxLayout *layout = main->ui->previewLayout;

	if (visible) {
		const int programIndex = layout->indexOf(main->programWidget);
		if (programIndex >= 0 && layout->indexOf(transitionPanel) == -1)
			layout->insertWidget(programIndex, transitionPanel);

		if (transitionPanel)
			transitionPanel->show();

		main->programOptions->hide();

		const int previewIndex = layout->indexOf(main->ui->previewContainer);
		if (previewIndex >= 0)
			layout->setStretch(previewIndex, 1);

		const int panelIndex = layout->indexOf(transitionPanel);
		if (panelIndex >= 0)
			layout->setStretch(panelIndex, 0);

		const int newProgramIndex = layout->indexOf(main->programWidget);
		if (newProgramIndex >= 0)
			layout->setStretch(newProgramIndex, 1);
	} else {
		if (transitionPanel)
			transitionPanel->hide();
		main->programOptions->show();
	}
}

void MixishSwitcher::SetInputBarVisible(bool visible)
{
	if (inputBar)
		inputBar->setVisible(visible);
}

void MixishSwitcher::UpdateHeaders()
{
	if (!main->IsPreviewProgramMode())
		return;

	QLabel *previewLabel = main->ui->previewLabel;
	QLabel *programLabel = main->programLabel;

	if (!previewLabel || !programLabel)
		return;

	previewLabel->setTextFormat(Qt::PlainText);
	programLabel->setTextFormat(Qt::PlainText);

	if (previewLabel->minimumHeight() != MixishTheme::MonitorHeaderHeight)
		previewLabel->setMinimumHeight(MixishTheme::MonitorHeaderHeight);
	if (previewLabel->maximumHeight() != MixishTheme::MonitorHeaderHeight)
		previewLabel->setMaximumHeight(MixishTheme::MonitorHeaderHeight);
	MixishTheme::SetRole(previewLabel, "previewHeader");
	MixishTheme::Apply(previewLabel);
	previewLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	previewLabel->setVisible(true);

	if (programLabel->minimumHeight() != MixishTheme::MonitorHeaderHeight)
		programLabel->setMinimumHeight(MixishTheme::MonitorHeaderHeight);
	if (programLabel->maximumHeight() != MixishTheme::MonitorHeaderHeight)
		programLabel->setMaximumHeight(MixishTheme::MonitorHeaderHeight);
	MixishTheme::SetRole(programLabel, "programHeader");
	MixishTheme::Apply(programLabel);
	programLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	programLabel->setVisible(true);

	OBSSource previewScene = main->GetCurrentSceneSource();
	OBSSource programScene = main->GetProgramSource();

	const QString previewName = previewScene ? QString::fromUtf8(obs_source_get_name(previewScene))
						 : tr("No scene");
	const QString programName = programScene ? QString::fromUtf8(obs_source_get_name(programScene))
						 : tr("No program");

	const QString previewText = tr("PREVIEW   %1").arg(previewName);
	const QString programText = tr("PROGRAM   %1").arg(programName);

	if (previewLabel->text() != previewText)
		previewLabel->setText(previewText);
	if (programLabel->text() != programText)
		programLabel->setText(programText);
}

void MixishSwitcher::ClearHeaderOverrides()
{
	if (main->ui->previewLabel) {
		main->ui->previewLabel->setMinimumHeight(0);
		main->ui->previewLabel->setMaximumHeight(QWIDGETSIZE_MAX);
		main->ui->previewLabel->setProperty("mixishRole", QVariant());
		main->ui->previewLabel->setStyleSheet(QString());
	}

	if (main->programLabel) {
		main->programLabel->setMinimumHeight(0);
		main->programLabel->setMaximumHeight(QWIDGETSIZE_MAX);
		main->programLabel->setProperty("mixishRole", QVariant());
		main->programLabel->setStyleSheet(QString());
	}
}

void MixishSwitcher::CaptureDockState()
{
	scenesDockVisible = main->ui->scenesDock->isVisible();
	sourcesDockVisible = main->ui->sourcesDock->isVisible();
	transitionsDockVisible = main->ui->transitionsDock->isVisible();
	mixerDockVisible = main->ui->mixerDock->isVisible();
	controlsDockVisible = main->controlsDock && main->controlsDock->isVisible();
	contextContainerVisible = main->ui->contextContainer && main->ui->contextContainer->isVisible();
}

void MixishSwitcher::ApplyDockState()
{
	main->ui->scenesDock->setVisible(scenesDockVisible);
	main->ui->sourcesDock->setVisible(sourcesDockVisible);
	main->ui->transitionsDock->setVisible(transitionsDockVisible);
	main->ui->mixerDock->setVisible(mixerDockVisible);
	if (main->controlsDock)
		main->controlsDock->setVisible(controlsDockVisible);
	if (main->ui->contextContainer)
		main->ui->contextContainer->setVisible(contextContainerVisible);
}

void MixishSwitcher::SetAudioMixerVisible(bool visible)
{
	if (!main->ui->mixerDock)
		return;

	main->ui->mixerDock->setVisible(visible);

	QAction *toggle = main->ui->mixerDock->toggleViewAction();
	if (toggle) {
		QSignalBlocker block(toggle);
		toggle->setChecked(visible);
	}

	if (mixishMode)
		mixerDockVisible = visible;
}

bool MixishSwitcher::IsAudioMixerVisible() const
{
	return main->ui->mixerDock && main->ui->mixerDock->isVisible();
}

QStringList MixishSwitcher::TransitionUuids() const
{
	QStringList uuids;
	for (const std::string &uuid : main->transitionUuids)
		uuids.push_back(QString::fromStdString(uuid));
	return uuids;
}

QString MixishSwitcher::TransitionName(const QString &uuid) const
{
	auto it = main->transitions.find(uuid.toStdString());
	if (it == main->transitions.end() || !it->second)
		return QString();
	return QString::fromUtf8(obs_source_get_name(it->second));
}

QString MixishSwitcher::CurrentTransitionUuid() const
{
	return QString::fromStdString(main->currentTransitionUuid);
}

QString MixishSwitcher::CutTransitionUuid() const
{
	if (!main->cutTransition)
		return QString();
	return QString::fromUtf8(obs_source_get_uuid(main->cutTransition));
}

QString MixishSwitcher::FadeTransitionUuid() const
{
	if (!main->fadeTransition)
		return QString();
	return QString::fromUtf8(obs_source_get_uuid(main->fadeTransition));
}

bool MixishSwitcher::FadeToBlackActive() const
{
	return main->prevFTBSource.Get() != nullptr;
}

int MixishSwitcher::TransitionDuration() const
{
	return main->GetTransitionDuration();
}

void MixishSwitcher::SetTransitionDuration(int ms)
{
	main->SetTransitionDuration(ms);
}

void MixishSwitcher::TriggerTransition(const QString &uuid)
{
	if (!main->IsPreviewProgramMode() || uuid.isEmpty())
		return;

	OBSSourceAutoRelease activeTransition = obs_get_output_source(0);
	if (activeTransition && obs_transition_is_active(activeTransition))
		return;

	main->SetCurrentTransition(uuid);
	PrimeMediaForTransition(main->GetCurrentSceneSource());
	main->TransitionClicked();
	ApplyAFV();
}

void MixishSwitcher::CutPreviewToProgram()
{
	CutToProgram(main->GetCurrentScene());
}

void MixishSwitcher::CutToProgram(OBSScene scene)
{
	if (!scene)
		return;

	OBSSource source = obs_scene_get_source(scene);
	if (!source)
		return;

	PrimeMediaForTransition(source);

	if (main->IsPreviewProgramMode()) {
		if (main->GetCurrentTransition() != main->cutTransition) {
			main->OverrideTransition(main->cutTransition);
			main->overridingTransition = true;
		}
		main->TransitionToScene(source, false, true, 0);
	} else {
		main->SetCurrentScene(source, true);
	}

	ApplyAFV();
}

void MixishSwitcher::ToggleFadeToBlack()
{
	if (!main->IsPreviewProgramMode())
		return;

	OBSSourceAutoRelease activeTransition = obs_get_output_source(0);
	if (activeTransition && obs_transition_is_active(activeTransition))
		return;

	if (!main->fadeTransition)
		return;

	if (main->GetCurrentTransition() != main->fadeTransition) {
		main->OverrideTransition(main->fadeTransition);
		main->overridingTransition = true;
	}

	main->TransitionToScene(main->GetCurrentSceneSource(), false, true, main->GetTransitionDuration(), true);
	ApplyAFV();
}

void MixishSwitcher::AddTransition()
{
	main->on_transitionAdd_clicked();
}

void MixishSwitcher::EditCurrentTransition()
{
	main->on_transitionProps_clicked();
}

void MixishSwitcher::SetTBarPosition(int value)
{
	if (!main->tBar)
		return;

	if (value > 0 && lastTBarValue == 0)
		PrimeMediaForTransition(main->GetCurrentSceneSource());
	lastTBarValue = value;

	{
		QSignalBlocker block(main->tBar);
		main->tBar->setValue(value);
	}

	main->TBarChanged(value);
	ApplyAFV();
}

void MixishSwitcher::ReleaseTBar()
{
	if (main->tBar)
		main->TBarReleased();
}

int MixishSwitcher::TBarPosition() const
{
	return main->tBar ? main->tBar->value() : 0;
}

bool MixishSwitcher::TBarActive() const
{
	return main->tBarActive;
}

void MixishSwitcher::ResetTBarIfIdle()
{
	if (!main || main->isClosing() || !main->tBar || main->tBarActive)
		return;

	QSignalBlocker block(main->tBar);
	main->tBar->setValue(0);
}

void MixishSwitcher::SelectScene(OBSScene scene)
{
	if (!scene)
		return;

	main->SetCurrentScene(obs_scene_get_source(scene));
}

void MixishSwitcher::AddInput()
{
	OBSBasicSourceSelect dialog(main, main->undo_s);
	MixishAddInputController controller(&dialog, this, main);
	controller.Setup();
	dialog.exec();
}

void MixishSwitcher::AddScene()
{
	main->on_actionAddScene_triggered();
}

void MixishSwitcher::OpenOutputSettings()
{
	main->on_action_Settings_triggered();
}

void MixishSwitcher::OpenRecordingSettings()
{
	MixishRecordingSettings dialog(main, main);
	dialog.exec();
}

void MixishSwitcher::OpenStreamingSettings()
{
	MixishStreamingSettings dialog(main, main);
	dialog.exec();
}

namespace {

struct DeepSearch {
	obs_source_t *needle = nullptr;
	int depth = 0;
	bool found = false;
};

bool DeepSearchItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *search = static_cast<DeepSearch *>(param);
	obs_source_t *source = item ? obs_sceneitem_get_source(item) : nullptr;
	if (!source)
		return true;

	if (source == search->needle) {
		search->found = true;
		return false;
	}

	if (search->depth < 32) {
		if (obs_scene_t *nested = obs_scene_from_source(source)) {
			DeepSearch inner;
			inner.needle = search->needle;
			inner.depth = search->depth + 1;
			obs_scene_enum_items(nested, DeepSearchItem, &inner);
			if (inner.found) {
				search->found = true;
				return false;
			}
		}
	}

	return true;
}

bool SceneContainsSource(obs_scene_t *scene, obs_source_t *needle, int depth = 0)
{
	if (!scene || !needle)
		return false;

	DeepSearch search;
	search.needle = needle;
	search.depth = depth;
	obs_scene_enum_items(scene, DeepSearchItem, &search);
	return search.found;
}

} // namespace

void MixishSwitcher::DeleteScene(OBSScene scene, bool ask)
{
	if (!scene)
		return;

	OBSSourceAutoRelease sceneSource = obs_scene_get_source(scene);
	if (!sceneSource)
		return;

	QListWidget *sceneList = main->ui->scenes;
	int targetRow = -1;

	for (int i = 0; i < sceneList->count(); ++i) {
		QListWidgetItem *item = sceneList->item(i);
		if (!item)
			continue;
		if (GetOBSRef<OBSScene>(item) == scene) {
			targetRow = i;
			break;
		}
	}

	if (targetRow < 0)
		return;

	/* Collect usage warnings: overlay channels and scenes/groups that
	 * contain this input as a layer. */
	QStringList uses;

	if (ask) {
		if (overlayController) {
			for (int i = 0; i < overlayController->ChannelCount(); ++i) {
				OBSSource assigned = overlayController->InputSource(i);
				if (!assigned)
					continue;
				if (assigned == sceneSource.Get()) {
					uses << tr("overlay OV%1").arg(i + 1);
				} else if (obs_scene_t *assignedScene =
						   obs_scene_from_source(assigned)) {
					if (SceneContainsSource(assignedScene, sceneSource.Get(), 1))
						uses << tr("overlay OV%1").arg(i + 1);
				}
			}
		}

		for (int i = 0; i < sceneList->count(); ++i) {
			QListWidgetItem *item = sceneList->item(i);
			if (!item)
				continue;
			OBSScene other = GetOBSRef<OBSScene>(item);
			if (!other || other == scene)
				continue;
			if (SceneContainsSource(other, sceneSource.Get(), 0))
				uses << tr("layer in \"%1\"")
						.arg(QString::fromUtf8(
							obs_source_get_name(obs_scene_get_source(other))));
		}
	}

	if (ask) {
		const QString name = QString::fromUtf8(obs_source_get_name(sceneSource));

		QMessageBox confirm(main);
		confirm.setIcon(QMessageBox::Warning);
		confirm.setWindowTitle(tr("Delete Input"));
		confirm.setText(tr("Delete \"%1\"?").arg(name));

		QString detail;
		if (!uses.isEmpty())
			detail = tr("This input is currently used as: %1.\n\n")
				 .arg(uses.join(QStringLiteral(", ")));
		detail += tr("The input and its sources will be removed from the scene collection.");
		confirm.setInformativeText(detail);

		QPushButton *deleteButton =
			confirm.addButton(tr("Delete"), QMessageBox::DestructiveRole);
		QPushButton *cancelButton =
			confirm.addButton(tr("No"), QMessageBox::RejectRole);
		confirm.setDefaultButton(cancelButton);
		confirm.setEscapeButton(cancelButton);
		confirm.exec();

		if (confirm.clickedButton() != deleteButton)
			return;
	}

	/* Release overlay channels that used this input before the source goes
	 * away, so no stage keeps a reference to a removed scene. */
	if (overlayController) {
		for (int i = 0; i < overlayController->ChannelCount(); ++i) {
			OBSSource assigned = overlayController->InputSource(i);
			if (!assigned)
				continue;
			if (assigned == sceneSource.Get()) {
				overlayController->Clear(i);
			} else if (obs_scene_t *assignedScene = obs_scene_from_source(assigned)) {
				if (SceneContainsSource(assignedScene, sceneSource.Get(), 1))
					overlayController->Clear(i);
			}
		}
	}

	/* Remove the scene like OBS does, then drop it from the scene list. */
	sceneList->setCurrentRow(targetRow);
	obs_source_remove(sceneSource);

	obs_enum_scenes(
		[](void *, obs_source_t *source) {
			if (strcmp(obs_source_get_id(source), "scene") == 0)
				obs_scene_prune_sources(obs_scene_from_source(source));
			return true;
		},
		nullptr);

	main->RemoveScene(OBSSource(sceneSource.Get()));

	if (inputBar)
		inputBar->UpdateStates();
}

void MixishSwitcher::OpenOverlayPanel()
{
	if (!overlayController)
		return;

	if (!overlayPanel) {
		overlayPanel = new MixishOverlayPanel(this, main, main);
		overlayPanel->setAttribute(Qt::WA_DeleteOnClose, false);
	}

	overlayPanel->Refresh();
	overlayPanel->show();
	overlayPanel->raise();
	overlayPanel->activateWindow();
}

void MixishSwitcher::RefreshOverlayUI()
{
	emit OverlaysChanged();
	if (overlayPanel)
		overlayPanel->Refresh();
}

void MixishSwitcher::RefreshSceneTiles()
{
	if (inputBar)
		inputBar->Rebuild();
}

/* ------------------------------------------------------------ Audio Follow
 * Video */

bool MixishAFVCollectAll(void *param, obs_source_t *source)
{
	auto *sources = static_cast<std::vector<obs_source_t *> *>(param);
	if (source)
		sources->push_back(source);
	return true;
}

struct MixishAFVSceneScan {
	QSet<obs_source_t *> *onAir = nullptr;
	int depth = 0;
};

void MixishAFVCollectScene(obs_scene_t *scene, MixishAFVSceneScan *scan);

bool MixishAFVCollectItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *scan = static_cast<MixishAFVSceneScan *>(param);
	obs_source_t *source = item ? obs_sceneitem_get_source(item) : nullptr;
	if (!source || scan->depth > 32)
		return true;

	scan->onAir->insert(source);

	if (obs_sceneitem_is_group(item)) {
		if (obs_scene_t *group = obs_group_from_source(source))
			MixishAFVCollectScene(group, scan);
		return true;
	}

	if (obs_scene_t *nested = obs_scene_from_source(source))
		MixishAFVCollectScene(nested, scan);

	return true;
}

void MixishAFVCollectScene(obs_scene_t *scene, MixishAFVSceneScan *scan)
{
	if (!scene || !scan)
		return;

	++scan->depth;
	obs_scene_enum_items(scene, MixishAFVCollectItem, scan);
	--scan->depth;
}

/* Adds every source rendered by the given scene source: the scene itself, its
 * groups, its nested scenes and their items. */
void MixishAFVCollectSource(obs_source_t *source, QSet<obs_source_t *> &onAir)
{
	if (!source || obs_source_removed(source))
		return;

	obs_scene_t *scene = obs_group_or_scene_from_source(source);
	if (!scene)
		return;

	onAir.insert(source);

	MixishAFVSceneScan scan;
	scan.onAir = &onAir;
	MixishAFVCollectScene(scene, &scan);
}

bool MixishSwitcher::IsAFVEnabled(obs_source_t *source)
{
	if (!source || obs_source_removed(source))
		return false;

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (!data)
		return false;

	return obs_data_get_bool(data, "mixish_afv");
}

bool MixishSwitcher::IsAFVMuted(obs_source_t *source) const
{
	return source && IsAFVEnabled(source) && !afvOnAir.contains(source);
}

/* The effective mute is userMuted OR "not on air". The two are kept in
 * separate places so an AFV mute never overwrites the user's choice. */
void MixishSwitcher::LoadAFVState(obs_source_t *source, AFVState &state)
{
	state.loaded = true;
	state.lastApplied = obs_source_muted(source);

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (data && obs_data_has_user_value(data, "mixish_user_muted"))
		state.userMuted = obs_data_get_bool(data, "mixish_user_muted");
	else
		state.userMuted = state.lastApplied;
}

void MixishSwitcher::SaveAFVUserMuted(obs_source_t *source, bool muted)
{
	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (data)
		obs_data_set_bool(data, "mixish_user_muted", muted);
}

void MixishSwitcher::ApplyAFV()
{
	if (!main || main->isClosing() || shuttingDown || collectionClearing)
		return;

	std::vector<obs_source_t *> sources;
	obs_enum_sources(MixishAFVCollectAll, &sources);

	bool anyEnabled = false;
	for (obs_source_t *source : sources) {
		if (IsAFVEnabled(source)) {
			anyEnabled = true;
			break;
		}
	}
	if (!anyEnabled) {
		afvOnAir.clear();
		if (!afvMutedUuids.isEmpty()) {
			afvMutedUuids.clear();
			emit AFVChanged();
		}
		return;
	}

	/* Program, both transition children while a transition runs, and every
	 * overlay stage that is on air. Keeping the outgoing side of a running
	 * transition in the set is what delays the AFV mute until the fade has
	 * finished, so the transition never cuts the audio early. */
	QSet<obs_source_t *> onAir;
	MixishAFVCollectSource(main->GetProgramSource(), onAir);

	OBSSourceAutoRelease transition = obs_get_output_source(0);
	if (transition && obs_transition_is_active(transition)) {
		for (enum obs_transition_target target : {OBS_TRANSITION_SOURCE_A,
							 OBS_TRANSITION_SOURCE_B}) {
			OBSSourceAutoRelease side = obs_transition_get_source(transition, target);
			MixishAFVCollectSource(side.Get(), onAir);
		}
	}

	if (overlayController) {
		for (int i = 0; i < overlayController->ChannelCount(); ++i) {
			if (!overlayController->IsOnAir(i))
				continue;
			OBSSource stage = obs_scene_get_source(overlayController->StageScene(i));
			MixishAFVCollectSource(stage.Get(), onAir);
		}
	}

	afvOnAir = onAir;
	QSet<QString> mutedNow;

	for (obs_source_t *source : sources) {
		if (!IsAFVEnabled(source))
			continue;

		const QString key = QString::fromUtf8(obs_source_get_uuid(source));
		AFVState state = afvStates.value(key);
		if (!state.loaded)
			LoadAFVState(source, state);

		const bool actual = obs_source_muted(source);
		if (!applyingAFV && actual != state.lastApplied) {
			/* The mute changed outside AFV (mixer button, OBS's
			 * own mixer): remember it as the user's choice. */
			state.userMuted = actual;
			SaveAFVUserMuted(source, actual);
			blog(LOG_INFO, "Mixish: AFV input '%s' user mute %s",
			     obs_source_get_name(source), actual ? "on" : "off");
		}

		const bool offAir = !onAir.contains(source);
		if (offAir)
			mutedNow.insert(key);

		const bool desired = state.userMuted || offAir;
		if (actual != desired) {
			applyingAFV = true;
			obs_source_set_muted(source, desired);
			applyingAFV = false;
			blog(LOG_DEBUG, "Mixish: AFV %s input '%s'",
			     desired ? "muting" : "unmuting", obs_source_get_name(source));
		}

		state.lastApplied = desired;
		state.loaded = true;
		afvStates.insert(key, state);
	}

	/* Only the on/off-air set is worth a repaint; the actual mute writes
	 * happen every tick but rarely change anything. */
	if (mutedNow != afvMutedUuids) {
		afvMutedUuids = mutedNow;
		emit AFVChanged();
	}
}

void MixishSwitcher::SetAFVEnabled(obs_source_t *source, bool enabled)
{
	if (!source || obs_source_removed(source))
		return;

	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (!data)
		return;

	const bool already = obs_data_get_bool(data, "mixish_afv");
	if (already == enabled) {
		ApplyAFV();
		emit AFVChanged();
		return;
	}

	const QString key = QString::fromUtf8(obs_source_get_uuid(source));
	AFVState state = afvStates.value(key);
	if (!state.loaded)
		LoadAFVState(source, state);

	if (enabled) {
		/* Freeze the current mute as the user's preference; AFV will
		 * take over the actual mute from here on. */
		state.userMuted = obs_source_muted(source);
		obs_data_set_bool(data, "mixish_user_muted", state.userMuted);
		blog(LOG_INFO, "Mixish: AFV enabled for input '%s' (user mute %s)",
		     obs_source_get_name(source), state.userMuted ? "on" : "off");
	} else {
		applyingAFV = true;
		if (obs_source_muted(source) != state.userMuted)
			obs_source_set_muted(source, state.userMuted);
		applyingAFV = false;
		state.lastApplied = state.userMuted;
		blog(LOG_INFO, "Mixish: AFV disabled for input '%s'",
		     obs_source_get_name(source));
	}

	obs_data_set_bool(data, "mixish_afv", enabled);
	state.loaded = true;
	afvStates.insert(key, state);

	ApplyAFV();

	if (main)
		main->SaveProject();

	emit AFVChanged();
}

static OBSSource MixishPrimaryInputSource(OBSScene scene)
{
	if (!scene)
		return nullptr;

	struct SourceSearch {
		OBSSource input;
		OBSSource any;
	} search;

	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *search = static_cast<SourceSearch *>(param);
			obs_source_t *source = obs_sceneitem_get_source(item);
			if (!source)
				return true;

			if (!search->any)
				search->any = source;

			if (obs_source_get_type(source) == OBS_SOURCE_TYPE_INPUT) {
				search->input = source;
				return false;
			}

			return true;
		},
		&search);

	if (search.input)
		return search.input;
	if (search.any)
		return search.any;
	return obs_scene_get_source(scene);
}

void MixishSwitcher::OpenInputProperties(OBSScene scene, int number)
{
	if (!scene || !main)
		return;

	OBSSource source = MixishPrimaryInputSource(scene);
	if (!source)
		return;

	if (inputProperties) {
		inputProperties->close();
		inputProperties = nullptr;
	}

	auto *dialog = new MixishInputProperties(main, main, this, scene, source, number);
	dialog->setAttribute(Qt::WA_DeleteOnClose, true);
	inputProperties = dialog;
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

static std::string MixishUniqueSourceName(const std::string &base)
{
	std::string stem = base.empty() ? "Input" : base;
	std::string candidate = stem;

	for (int suffix = 2;; ++suffix) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(candidate.c_str());
		if (!existing)
			break;
		candidate = stem + " " + std::to_string(suffix);
	}

	return candidate;
}

OBSScene MixishSwitcher::CreateInputScene(OBSSource source, int number, const QString &sceneName)
{
	if (!source)
		return nullptr;

	const std::string baseName = sceneName.isEmpty()
					     ? std::string(obs_source_get_name(source))
					     : sceneName.toStdString();
	const std::string uniqueSceneName = MixishUniqueSourceName(baseName);

	OBSSceneAutoRelease scene = obs_scene_create(uniqueSceneName.c_str());
	if (!scene)
		return nullptr;

	obs_scene_add(scene, source);
	obs_source_t *sceneSource = obs_scene_get_source(scene);
	if (!sceneSource)
		return nullptr;

	/* Add the scene to the OBS scene list without selecting it. The input
	 * remains hidden until the operator sends it to Preview. Guard against
	 * double-inserting the same scene if the create path is re-entered. */
	bool alreadyListed = false;
	for (int i = 0; i < main->ui->scenes->count(); ++i) {
		QListWidgetItem *listItem = main->ui->scenes->item(i);
		if (!listItem)
			continue;
		if (GetOBSRef<OBSScene>(listItem) == scene.Get()) {
			alreadyListed = true;
			break;
		}
	}

	if (!alreadyListed) {
		main->AddScene(OBSSource(sceneSource));
	} else {
		blog(LOG_WARNING, "Mixish: scene '%s' is already in the scene list", uniqueSceneName.c_str());
	}

	if (number >= 1 && number <= 9) {
		int currentIndex = -1;
		for (int i = 0; i < main->ui->scenes->count(); ++i) {
			QListWidgetItem *listItem = main->ui->scenes->item(i);
			if (!listItem)
				continue;
			OBSScene itemScene = GetOBSRef<OBSScene>(listItem);
			if (itemScene == scene.Get()) {
				currentIndex = i;
				break;
			}
		}

		if (currentIndex >= 0) {
			const int targetIndex = std::clamp(number - 1, 0, main->ui->scenes->count() - 1);
			if (targetIndex != currentIndex) {
				QListWidgetItem *item = main->ui->scenes->takeItem(currentIndex);
				main->ui->scenes->insertItem(targetIndex, item);
			}
		}
	}

	main->SaveProject();
	RefreshSceneTiles();

	return OBSScene(scene.Get());
}

namespace {

/* Studio Mode can run a private duplicate of a scene, so the source in the
 * Preview/Program/transition slot is not necessarily the scene source that
 * appears in the scene list. Collect the media sources themselves instead of
 * matching scenes, which works for duplicates, groups and nested scenes. */
struct MixishAirMediaScan {
	MixishPlaylistManager *playlists = nullptr;
	QSet<obs_source_t *> *media = nullptr;
	int depth = 0;
};

void MixishCollectAirMedia(obs_scene_t *scene, MixishAirMediaScan *scan);

bool MixishCollectAirMediaItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *scan = static_cast<MixishAirMediaScan *>(param);
	obs_source_t *source = item ? obs_sceneitem_get_source(item) : nullptr;
	if (!source || scan->depth > 32)
		return true;

	if (obs_sceneitem_is_group(item)) {
		if (obs_scene_t *group = obs_group_from_source(source))
			MixishCollectAirMedia(group, scan);
		return true;
	}

	if (obs_scene_t *nested = obs_scene_from_source(source)) {
		MixishCollectAirMedia(nested, scan);
		return true;
	}

	/* Playlist media has its own controller and must keep its own
	 * activation/showing lifecycle. */
	if (scan->playlists && scan->playlists->IsPlaylistSource(source))
		return true;

	if (obs_source_get_output_flags(source) & OBS_SOURCE_CONTROLLABLE_MEDIA)
		scan->media->insert(source);

	return true;
}

void MixishCollectAirMedia(obs_scene_t *scene, MixishAirMediaScan *scan)
{
	if (!scene || !scan)
		return;

	++scan->depth;
	obs_scene_enum_items(scene, MixishCollectAirMediaItem, scan);
	--scan->depth;
}

/* Playback behaviour of a media input, stored in the source's private
 * settings so it survives restarts with the scene collection. Defaults match
 * vMix: play when the transition brings it on air, do not restart, pause once
 * the transition that took it off air has finished. */
struct MixishMediaOptions {
	bool playWithTransition = true;
	bool restartWithTransition = false;
	bool pauseAfterTransition = true;
};

MixishMediaOptions MixishMediaOptionsFor(obs_source_t *source)
{
	MixishMediaOptions options;
	OBSDataAutoRelease data = obs_source_get_private_settings(source);
	if (!data)
		return options;

	if (obs_data_has_user_value(data, "mixish_play_with_transition"))
		options.playWithTransition = obs_data_get_bool(data, "mixish_play_with_transition");
	if (obs_data_has_user_value(data, "mixish_restart_with_transition"))
		options.restartWithTransition = obs_data_get_bool(data, "mixish_restart_with_transition");
	if (obs_data_has_user_value(data, "mixish_pause_after_transition"))
		options.pauseAfterTransition = obs_data_get_bool(data, "mixish_pause_after_transition");
	return options;
}

struct MixishMediaCandidate {
	obs_source_t *source = nullptr;
};

struct MixishMediaScan {
	MixishPlaylistManager *playlists = nullptr;
	QVector<MixishMediaCandidate> *candidates = nullptr;
};

void MixishScanSceneMedia(obs_scene_t *scene, MixishMediaScan *scan);

bool MixishScanSceneItem(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *scan = static_cast<MixishMediaScan *>(param);
	obs_source_t *source = item ? obs_sceneitem_get_source(item) : nullptr;
	if (!source)
		return true;

	if (obs_sceneitem_is_group(item)) {
		if (obs_scene_t *group = obs_group_from_source(source))
			MixishScanSceneMedia(group, scan);
		return true;
	}

	if (obs_scene_t *nested = obs_scene_from_source(source)) {
		MixishScanSceneMedia(nested, scan);
		return true;
	}

	/* Playlist media has its own controller and must keep its own
	 * activation/showing lifecycle. */
	if (scan->playlists && scan->playlists->IsPlaylistSource(source))
		return true;

	if ((obs_source_get_output_flags(source) & OBS_SOURCE_CONTROLLABLE_MEDIA) == 0)
		return true;

	for (const MixishMediaCandidate &candidate : *scan->candidates) {
		if (candidate.source == source)
			return true;
	}

	MixishMediaCandidate candidate;
	candidate.source = source;
	scan->candidates->push_back(candidate);
	return true;
}

void MixishScanSceneMedia(obs_scene_t *scene, MixishMediaScan *scan)
{
	if (!scene || !scan)
		return;

	obs_scene_enum_items(scene, MixishScanSceneItem, scan);
}

} // namespace

/* Called just before a transition starts, so the incoming clip is already
 * playing (or restarted, if configured) on the first frame of the fade
 * instead of after it. */
void MixishSwitcher::PrimeMediaForTransition(OBSSource destination)
{
	if (!destination)
		return;

	obs_scene_t *scene = obs_group_or_scene_from_source(destination);
	if (!scene)
		return;

	QSet<obs_source_t *> media;
	MixishAirMediaScan scan;
	scan.playlists = playlistManager;
	scan.media = &media;
	MixishCollectAirMedia(scene, &scan);

	for (obs_source_t *source : media) {
		MixishMediaOptions options = MixishMediaOptionsFor(source);
		const enum obs_media_state state = obs_source_media_get_state(source);

		if (options.restartWithTransition || state == OBS_MEDIA_STATE_ENDED ||
		    state == OBS_MEDIA_STATE_STOPPED) {
			obs_source_media_restart(source);
			blog(LOG_INFO, "Mixish: restarting media input '%s' with transition",
			     obs_source_get_name(source));
		} else if (options.playWithTransition) {
			obs_source_media_play_pause(source, false);
			blog(LOG_INFO, "Mixish: playing media input '%s' with transition",
			     obs_source_get_name(source));
		}

		for (MediaHold &hold : mediaHolds) {
			OBSSource held = OBSGetStrongRef(hold.source);
			if (held.Get() == source) {
				hold.pausedByUs = false;
				hold.wasOnAir = true;
				break;
			}
		}
	}
}

void MixishSwitcher::UpdateMediaActivity()
{
	if (!main || main->isClosing() || !mixishMode) {
		ReleaseMediaHolds();
		return;
	}

	HookSceneItemSignals();

	OBSSourceAutoRelease transition = obs_get_output_source(0);
	const bool transitionActive = transition && obs_transition_is_active(transition);

	/* Only Program and the two transition children are on air. Preview is
	 * deliberately excluded: selecting a clip in Preview must not start it,
	 * and leaving Preview must not pause a clip that is still on Program. */
	QSet<obs_source_t *> airMedia;
	auto collectFrom = [this, &airMedia](obs_source_t *source) {
		if (!source)
			return;
		obs_scene_t *scene = obs_group_or_scene_from_source(source);
		if (!scene)
			return;

		MixishAirMediaScan scan;
		scan.playlists = playlistManager;
		scan.media = &airMedia;
		MixishCollectAirMedia(scene, &scan);
	};

	if (OBSSource program = main->GetProgramSource())
		collectFrom(program.Get());

	if (transitionActive) {
		for (enum obs_transition_target target :
		     {OBS_TRANSITION_SOURCE_A, OBS_TRANSITION_SOURCE_B}) {
			OBSSourceAutoRelease source = obs_transition_get_source(transition, target);
			collectFrom(source.Get());
		}

		/* Fallback for transitions that do not go through the Mixish
		 * buttons (hotkeys, websocket, quick transitions). */
		if (!transitionWasActive) {
			OBSSourceAutoRelease destination =
				obs_transition_get_source(transition, OBS_TRANSITION_SOURCE_B);
			PrimeMediaForTransition(OBSSource(destination.Get()));
		}
	}
	transitionWasActive = transitionActive;

	QVector<MixishMediaCandidate> candidates;
	if (main->ui->scenes) {
		for (int i = 0; i < main->ui->scenes->count(); ++i) {
			QListWidgetItem *item = main->ui->scenes->item(i);
			OBSScene scene = item ? GetOBSRef<OBSScene>(item) : nullptr;
			if (!scene)
				continue;

			MixishMediaScan scan;
			scan.playlists = playlistManager;
			scan.candidates = &candidates;
			MixishScanSceneMedia(scene, &scan);
		}
	}

	QSet<obs_source_t *> activeSources;

	for (const MixishMediaCandidate &candidate : candidates) {
		if (!candidate.source)
			continue;

		const bool onAir = airMedia.contains(candidate.source);
		activeSources.insert(candidate.source);

		MediaHold *hold = nullptr;
		for (MediaHold &existing : mediaHolds) {
			OBSSource held = OBSGetStrongRef(existing.source);
			if (held.Get() == candidate.source) {
				hold = &existing;
				break;
			}
		}

		if (!hold) {
			MediaHold fresh;
			fresh.source = OBSGetWeakRef(candidate.source);
			mediaHolds.push_back(fresh);
			hold = &mediaHolds.last();

			/* One activation reference keeps the source decoding even
			 * while its scene is off Program. */
			obs_source_inc_active(candidate.source);
			blog(LOG_INFO, "Mixish: keeping media input '%s' active",
			     obs_source_get_name(candidate.source));
		}

		const MixishMediaOptions options = MixishMediaOptionsFor(candidate.source);

		if (onAir) {
			hold->wasOnAir = true;
			hold->userStarted = false;

			if (hold->pausedByUs) {
				obs_source_media_play_pause(candidate.source, false);
				hold->pausedByUs = false;
				blog(LOG_INFO, "Mixish: resuming media input '%s' (on program)",
				     obs_source_get_name(candidate.source));
			}
		} else if (!transitionActive) {
			if (hold->wasOnAir) {
				/* The transition that took this input off air has
				 * finished; only now may the clip pause, so the
				 * outgoing fade always gets moving video instead of
				 * a frozen frame. */
				hold->wasOnAir = false;

				if (options.pauseAfterTransition && !hold->pausedByUs &&
				    obs_source_media_get_state(candidate.source) ==
					    OBS_MEDIA_STATE_PLAYING) {
					obs_source_media_play_pause(candidate.source, true);
					hold->pausedByUs = true;
					blog(LOG_INFO,
					     "Mixish: pausing media input '%s' (transition finished)",
					     obs_source_get_name(candidate.source));
				}
			} else if (options.pauseAfterTransition && !hold->userStarted &&
				   !hold->autoParked && !hold->pausedByUs &&
				   obs_source_media_get_state(candidate.source) ==
					   OBS_MEDIA_STATE_PLAYING) {
				/* A clip that is only in Preview (or in a scene
				 * nobody is showing) must not run on its own: OBS
				 * starts it when the scene becomes visible. Park
				 * it on its current frame so it continues from
				 * there when the user asks for it. This only
				 * catches the initial autoplay; playing it again
				 * afterwards is treated as intentional. */
				obs_source_media_play_pause(candidate.source, true);
				hold->pausedByUs = true;
				hold->autoParked = true;
				blog(LOG_INFO, "Mixish: pausing media input '%s' (off air)",
				     obs_source_get_name(candidate.source));
			}
		}
	}

	/* Let go of media that left the scene list. Expired weak references are
	 * dropped without touching the destroyed source. */
	for (int i = mediaHolds.size() - 1; i >= 0; --i) {
		MediaHold &hold = mediaHolds[i];
		OBSSource source = OBSGetStrongRef(hold.source);
		if (!source) {
			mediaHolds.removeAt(i);
			continue;
		}

		if (activeSources.contains(source.Get()))
			continue;

		if (hold.pausedByUs)
			obs_source_media_play_pause(source, false);
		obs_source_dec_active(source);
		blog(LOG_INFO, "Mixish: releasing media input '%s'", obs_source_get_name(source));
		mediaHolds.removeAt(i);
	}
}

/* The user pressed play on a Mixish transport. Remember that so the off-air
 * parking rule does not pause the clip again right away. */
void MixishSwitcher::MarkUserPlayback(obs_source_t *source)
{
	if (!source)
		return;

	for (MediaHold &hold : mediaHolds) {
		OBSSource held = OBSGetStrongRef(hold.source);
		if (held.Get() != source)
			continue;

		hold.userStarted = true;
		hold.pausedByUs = false;
		blog(LOG_INFO, "Mixish: media input '%s' started by the user",
		     obs_source_get_name(source));
		break;
	}
}

void MixishSwitcher::ReleaseMediaHolds()
{
	const QVector<MediaHold> holds = mediaHolds;
	mediaHolds.clear();

	for (const MediaHold &hold : holds) {
		OBSSource source = OBSGetStrongRef(hold.source);
		if (!source)
			continue;

		if (hold.pausedByUs)
			obs_source_media_play_pause(source, false);
		obs_source_dec_active(source);
	}
}

void MixishSwitcher::HookSceneItemSignals()
{
	if (!main || !main->ui->scenes)
		return;

	for (int i = 0; i < main->ui->scenes->count(); ++i) {
		QListWidgetItem *item = main->ui->scenes->item(i);
		OBSScene scene = item ? GetOBSRef<OBSScene>(item) : nullptr;
		OBSSource sceneSource = scene ? obs_scene_get_source(scene) : nullptr;
		if (!sceneSource)
			continue;

		const char *uuid = obs_source_get_uuid(sceneSource);
		if (!uuid || !*uuid)
			continue;

		const QString key = QString::fromUtf8(uuid);
		if (hookedSceneUuids.contains(key))
			continue;

		signal_handler_t *handler = obs_source_get_signal_handler(sceneSource);
		if (!handler)
			continue;

		signal_handler_connect(handler, "item_remove", &MixishSwitcher::SceneItemRemoved, this);
		hookedSceneUuids.insert(key);
		hookedScenes.push_back(OBSGetWeakRef(sceneSource));
	}
}

void MixishSwitcher::UnhookSceneItemSignals()
{
	for (const OBSWeakSource &weak : hookedScenes) {
		OBSSource source = OBSGetStrongRef(weak);
		if (!source)
			continue;

		signal_handler_t *handler = obs_source_get_signal_handler(source);
		if (handler)
			signal_handler_disconnect(handler, "item_remove",
						  &MixishSwitcher::SceneItemRemoved, this);
	}

	hookedScenes.clear();
	hookedSceneUuids.clear();
}

void MixishSwitcher::SceneItemRemoved(void *data, calldata_t *params)
{
	auto *self = static_cast<MixishSwitcher *>(data);
	if (!self || !params)
		return;

	/* During collection clear every scene is already on its way out, and
	 * touching the UI list from a queued callback would race OBS's own
	 * teardown. */
	if (self->shuttingDown || self->collectionClearing)
		return;

	auto *scene = static_cast<obs_scene_t *>(calldata_ptr(params, "scene"));
	obs_source_t *sceneSource = scene ? obs_scene_get_source(scene) : nullptr;
	if (!sceneSource)
		return;

	OBSSource sceneRef = sceneSource;
	QMetaObject::invokeMethod(
		self, [self, sceneRef]() { self->ScheduleEmptyScenePrune(sceneRef.Get()); },
		Qt::QueuedConnection);
}

void MixishSwitcher::ScheduleEmptyScenePrune(obs_source_t *sceneSource)
{
	if (!sceneSource)
		return;

	/* A queued prune can outlive the event that scheduled it; never touch
	 * the scene list once the collection is being torn down. */
	if (shuttingDown || collectionClearing)
		return;

	OBSSource sceneRef = sceneSource;

	/* The scene item is detached synchronously, but OBS finishes cleaning up
	 * the removed source on a later tick. Give it a moment before deciding
	 * the scene is empty. */
	QTimer::singleShot(250, this, [this, sceneRef]() {
		if (!sceneRef || !main || main->isClosing() || !main->ui->scenes)
			return;

		bool listed = false;
		for (int i = 0; i < main->ui->scenes->count(); ++i) {
			QListWidgetItem *item = main->ui->scenes->item(i);
			OBSScene scene = item ? GetOBSRef<OBSScene>(item) : nullptr;
			if (scene && obs_scene_get_source(scene) == sceneRef.Get()) {
				listed = true;
				break;
			}
		}

		if (!listed)
			return;

		obs_scene_t *scene = obs_scene_from_source(sceneRef);
		if (!scene)
			return;

		int itemCount = 0;
		obs_scene_enum_items(
			scene,
			[](obs_scene_t *, obs_sceneitem_t *, void *param) {
				++(*static_cast<int *>(param));
				return true;
			},
			&itemCount);

		if (itemCount > 0)
			return;

		const char *name = obs_source_get_name(sceneRef);
		blog(LOG_INFO, "Mixish: removing empty input scene '%s'", name ? name : "");

		obs_source_remove(sceneRef);
		main->RemoveScene(sceneRef);

		if (inputBar)
			inputBar->Rebuild();
	});
}

void MixishSwitcher::OpenSceneMenu(OBSScene scene, QWidget *anchor)
{
	if (!scene)
		return;

	SelectScene(scene);

	auto *menu = new QMenu(main);
	menu->setAttribute(Qt::WA_DeleteOnClose);

	QAction *properties = menu->addAction(tr("Input Properties..."));
	connect(properties, &QAction::triggered, menu, [this, scene]() { OpenInputProperties(scene); });

	menu->addSeparator();

	QAction *rename = menu->addAction(tr("Rename Scene"));
	connect(rename, &QAction::triggered, main, &OBSBasic::EditSceneName);

	QAction *filters = menu->addAction(tr("Scene Filters..."));
	connect(filters, &QAction::triggered, main, &OBSBasic::OpenSceneFilters);

	QAction *duplicate = menu->addAction(tr("Duplicate Scene"));
	connect(duplicate, &QAction::triggered, main, &OBSBasic::DuplicateSelectedScene);

	menu->addSeparator();

	QAction *deleteAction = menu->addAction(tr("Delete Input…"));
	connect(deleteAction, &QAction::triggered, menu, [this, scene]() { DeleteScene(scene); });

	menu->addSeparator();

	QMenu *colorMenu = menu->addMenu(tr("Color Tag"));
	const auto &palette = MixishInputTile::Palette();
	for (const QColor &color : palette) {
		QPixmap swatch(12, 12);
		swatch.fill(color);
		QAction *colorAction = colorMenu->addAction(QIcon(swatch), color.name());
		connect(colorAction, &QAction::triggered, menu, [this, scene, color]() {
			MixishInputTile::SetSceneColor(scene, color);
			main->SaveProject();
			RefreshSceneTiles();
		});
	}
	colorMenu->addSeparator();
	QAction *clearColor = colorMenu->addAction(tr("Clear"));
	connect(clearColor, &QAction::triggered, menu, [this, scene]() {
		MixishInputTile::SetSceneColor(scene, QColor());
		main->SaveProject();
		RefreshSceneTiles();
	});

	menu->addSeparator();

	/* Scene-transition overrides stay available from OBS's own scene list
	 * menu; keeping them out of the tile menu keeps this menu compact. */

	const QPoint position = anchor ? anchor->mapToGlobal(QPoint(0, anchor->height() + 2))
				       : (QCursor::pos() + QPoint(8, 8));
	QTimer::singleShot(0, menu, [menu, position]() { menu->popup(position); });
}

void MixishSwitcher::SaveSplitterState()
{
	if (!mainSplitter)
		return;

	const QByteArray state = mainSplitter->saveState().toBase64();
	config_set_string(App()->GetUserConfig(), "BasicWindow", "MixishSplitterState", state.constData());
	config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
}

void MixishSwitcher::RestoreSplitterState()
{
	if (!mainSplitter)
		return;

	config_t *config = App()->GetUserConfig();
	const char *stored = config_get_string(config, "BasicWindow", "MixishSplitterState");
	if (stored && *stored) {
		QByteArray state = QByteArray::fromBase64(QByteArray(stored));
		if (mainSplitter->restoreState(state))
			return;
	}

	const int total = std::max(main->height(), 600);
	mainSplitter->setSizes({std::max(360, total - 240), 220});
}



