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

#include "MixishReplayController.hpp"
#include "MixishSwitcher.hpp"

#include <widgets/OBSBasic.hpp>

#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <util/platform.h>

#include <QMetaObject>

#include "moc_MixishReplayController.cpp"

#include <algorithm>

MixishReplayController::MixishReplayController(MixishSwitcher *switcher_, OBSBasic *main_)
	: QObject(switcher_),
	  switcher(switcher_),
	  main(main_)
{
	LoadLength();
	RefreshLastFile();

	if (main) {
		/* The output handler reports whether the profile has a replay
		 * buffer at all, so the button can explain itself instead of
		 * silently doing nothing. */
		connect(main, &OBSBasic::ReplayBufEnabled, this, [this](bool enabled) {
			available = enabled;
			emit Changed();
		});
	}

	obs_frontend_add_event_callback(&MixishReplayController::FrontendEvent, this);
}

MixishReplayController::~MixishReplayController()
{
	obs_frontend_remove_event_callback(&MixishReplayController::FrontendEvent, this);
}

bool MixishReplayController::IsActive() const
{
	return obs_frontend_replay_buffer_active();
}

void MixishReplayController::Start()
{
	obs_frontend_replay_buffer_start();
	emit Changed();
}

void MixishReplayController::Stop()
{
	restartPending = false;
	obs_frontend_replay_buffer_stop();
	emit Changed();
}

void MixishReplayController::Save()
{
	/* OBS ignores a save while the buffer is stopped; do not pretend one
	 * happened. */
	if (!obs_frontend_replay_buffer_active())
		return;

	saving = true;
	emit Changed();
	obs_frontend_replay_buffer_save();
}

void MixishReplayController::SetLengthSeconds(int seconds)
{
	seconds = std::clamp(seconds, 5, 1200);
	if (seconds == lengthSeconds)
		return;

	lengthSeconds = seconds;

	config_t *config = obs_frontend_get_profile_config();
	if (config) {
		/* Both output modes keep their own copy of the replay buffer
		 * settings, and the profile may switch between them. */
		config_set_int(config, "SimpleOutput", "RecRBTime", seconds);
		config_set_int(config, "AdvOut", "RecRBTime", seconds);
		config_save_safe(config, "tmp", nullptr);
	}

	/* The replay output reads RecRBTime when it is created, so an active
	 * buffer has to be rebuilt for the new length to apply. */
	if (obs_frontend_replay_buffer_active()) {
		restartPending = true;
		obs_frontend_replay_buffer_stop();
	}

	emit Changed();
}

void MixishReplayController::LoadLength()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return;

	/* SimpleOutput is the default mode and always carries the value; fall
	 * back to Advance only if a profile predates it. */
	if (config_has_user_value(config, "SimpleOutput", "RecRBTime"))
		lengthSeconds = config_get_int(config, "SimpleOutput", "RecRBTime");
	else if (config_has_user_value(config, "AdvOut", "RecRBTime"))
		lengthSeconds = config_get_int(config, "AdvOut", "RecRBTime");

	lengthSeconds = std::clamp(lengthSeconds, 5, 1200);
}

void MixishReplayController::RefreshLastFile()
{
	char *path = obs_frontend_get_last_replay();
	if (!path)
		return;

	const QString next = QString::fromUtf8(path);
	bfree(path);

	if (!next.isEmpty() && next != lastFile)
		lastFile = next;
}

void MixishReplayController::FrontendEvent(enum obs_frontend_event event, void *data)
{
	auto *self = static_cast<MixishReplayController *>(data);
	if (!self)
		return;

	/* Events arrive from the frontend thread; marshal to the GUI thread
	 * before touching widget-visible state. */
	QMetaObject::invokeMethod(
		self, [self, event]() { self->HandleFrontendEvent(int(event)); },
		Qt::QueuedConnection);
}

void MixishReplayController::HandleFrontendEvent(int event)
{
	switch (obs_frontend_event(event)) {
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVING:
		saving = true;
		emit Changed();
		break;

	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED:
		saving = false;
		RefreshLastFile();
		emit Saved(lastFile);
		emit Changed();
		break;

	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED:
		available = true;
		emit Changed();
		break;

	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
		saving = false;
		emit Changed();
		if (restartPending) {
			restartPending = false;
			obs_frontend_replay_buffer_start();
		}
		break;

	default:
		break;
	}
}
