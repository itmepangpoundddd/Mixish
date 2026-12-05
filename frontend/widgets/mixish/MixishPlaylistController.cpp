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

#include "MixishPlaylistController.hpp"
#include "MixishPlaylistManager.hpp"

#include <util/platform.h>

#include <QFileInfo>
#include <QMetaObject>
#include <QTimer>

#include <algorithm>
#include <functional>

#include "moc_MixishPlaylistController.cpp"

namespace {

/* Gapless preload: start decoding the next item this long before the
 * current one ends. Clips shorter than twice this are not preloaded. */
constexpr double kPreloadSeconds = 0.8;
constexpr double kPreloadMinDuration = kPreloadSeconds * 2.0;
/* Resuming a paused decoder costs about one frame of media-thread latency,
 * so the preloaded source is set playing this long before the boundary
 * while it is still hidden and muted. The swap then only changes
 * visibility and mute, which is what makes the handoff instant. */
constexpr double kPreRollSeconds = 0.04;

bool PathIsRemote(const QString &path)
{
	return path.contains(QStringLiteral("://"));
}

bool PathAvailable(const MixishPlaylistItem &item)
{
	if (item.path.isEmpty())
		return false;
	if (PathIsRemote(item.path))
		return true;
	return QFileInfo::exists(item.path);
}

QString ItemLabel(const MixishPlaylistItem &item)
{
	if (!item.name.isEmpty())
		return item.name;

	const QString fileName = QFileInfo(item.path).fileName();
	return fileName.isEmpty() ? item.path : fileName;
}

} // namespace

MixishPlaylistController::MixishPlaylistController(MixishPlaylistManager *manager_,
						   const QString &sceneUuid_,
						   const QString &mediaUuid_,
						   const QVector<MixishPlaylistItem> &items_)
	: QObject(manager_),
	  manager(manager_),
	  sceneUuid(sceneUuid_),
	  mediaUuid(mediaUuid_),
	  items(items_)
{
	preloadTimer = new QTimer(this);
	preloadTimer->setSingleShot(true);
	connect(preloadTimer, &QTimer::timeout, this, &MixishPlaylistController::StartPreload);
}

MixishPlaylistController::~MixishPlaylistController()
{
	DisconnectMedia();
}

QString MixishPlaylistController::MediaSourceName() const
{
	obs_source_t *active = ActiveSource();
	return active ? QString::fromUtf8(obs_source_get_name(active)) : QString();
}

obs_source_t *MixishPlaylistController::ActiveSource() const
{
	if (activeSecondary && mediaB)
		return mediaB.Get();
	return media.Get();
}

obs_source_t *MixishPlaylistController::IdleSource() const
{
	if (!mediaB)
		return nullptr;
	return activeSecondary ? media.Get() : mediaB.Get();
}

bool MixishPlaylistController::OwnsSource(obs_source_t *source) const
{
	return source && (source == media.Get() || source == mediaB.Get());
}

obs_sceneitem_t *MixishPlaylistController::FindItem(obs_source_t *source) const
{
	OBSScene sceneRef = Scene();
	if (!sceneRef || !source)
		return nullptr;

	const char *name = obs_source_get_name(source);
	if (!name || !*name)
		return nullptr;
	return obs_scene_find_source(sceneRef, name);
}

void MixishPlaylistController::SetSourceVisible(obs_source_t *source, bool visible)
{
	obs_sceneitem_t *item = FindItem(source);
	if (item)
		obs_sceneitem_set_visible(item, visible);
}

void MixishPlaylistController::SetSourceAudible(obs_source_t *source, bool audible)
{
	if (source)
		obs_source_set_muted(source, !audible);
}

OBSScene MixishPlaylistController::Scene() const
{
	if (!sceneSource)
		return OBSScene();

	obs_scene_t *scene = obs_scene_from_source(sceneSource.Get());
	return scene ? OBSScene(scene) : OBSScene();
}

QString MixishPlaylistController::SceneName() const
{
	return sceneSource ? QString::fromUtf8(obs_source_get_name(sceneSource.Get())) : QString();
}

QString MixishPlaylistController::NextUpName() const
{
	int next = NextValidIndex(current);
	if (next < 0 && looping)
		next = FirstValidIndex();
	if (next < 0)
		return QString();
	return ItemLabel(items[next]);
}

void MixishPlaylistController::SetScene(OBSScene scene, obs_source_t *mediaSource,
					obs_source_t *secondSource)
{
	DisconnectMedia();

	sceneSource = scene ? OBSSource(obs_scene_get_source(scene)) : OBSSource();
	media = OBSSource(mediaSource);
	mediaB = OBSSource(secondSource);
	activeSecondary = false;

	/* A starts as the playing source, B waits hidden and muted. */
	if (mediaB && media) {
		SetSourceVisible(media.Get(), true);
		SetSourceAudible(media.Get(), true);
		SetSourceVisible(mediaB.Get(), false);
		SetSourceAudible(mediaB.Get(), false);
	}

	ConnectMedia();
	emit Changed();
}

void MixishPlaylistController::ConnectMedia()
{
	obs_source_t *active = ActiveSource();
	if (!active || mediaSignals)
		return;

	mediaSignals = obs_source_get_signal_handler(active);
	if (!mediaSignals)
		return;

	signal_handler_connect(mediaSignals, "media_ended", OnMediaEnded, this);
	signal_handler_connect(mediaSignals, "media_started", OnMediaStarted, this);
}

void MixishPlaylistController::DetachSignals()
{
	if (!mediaSignals)
		return;

	signal_handler_disconnect(mediaSignals, "media_ended", OnMediaEnded, this);
	signal_handler_disconnect(mediaSignals, "media_started", OnMediaStarted, this);
	mediaSignals = nullptr;
}

void MixishPlaylistController::DisconnectMedia()
{
	CancelPreload();

	if (playlistVisible) {
		if (media)
			obs_source_dec_showing(media.Get());
		if (mediaB)
			obs_source_dec_showing(mediaB.Get());
		playlistVisible = false;
	}

	DetachSignals();
}

void MixishPlaylistController::SetPlaylistVisible(bool visible)
{
	if (playlistVisible == visible)
		return;

	playlistVisible = visible;
	if (!media)
		return;

	blog(LOG_INFO, "Mixish playlist: '%s' %s", obs_source_get_name(media.Get()),
	     visible ? "on air" : "off air");

	if (visible) {
		/* Preview does not add a show reference for its scene, so the
		 * native media source would not restart there. Holding our own
		 * reference makes Preview and Program behave the same, and
		 * starting explicitly avoids depending on OBS's activate
		 * callback, which is not emitted for AUX_VIEW sources. The idle
		 * source needs the same reference: ffmpeg_source only restarts
		 * a showing source, and preloading uses restart(). */
		obs_source_inc_showing(media.Get());
		if (mediaB) {
			obs_source_inc_showing(mediaB.Get());
			SetSourceVisible(mediaB.Get(), false);
			SetSourceAudible(mediaB.Get(), false);
		}

		if (autoFirst) {
			const int first = FirstValidIndex();
			if (first >= 0 && SwitchTo(first, true))
				return;
		}

		obs_source_media_restart(ActiveSource());
		SchedulePreload();
	} else {
		CancelPreload();
		if (media) {
			obs_source_dec_showing(media.Get());
			obs_source_media_stop(media.Get());
		}
		if (mediaB) {
			obs_source_dec_showing(mediaB.Get());
			obs_source_media_stop(mediaB.Get());
			SetSourceAudible(mediaB.Get(), false);
			SetSourceVisible(mediaB.Get(), false);
		}
	}
}

void MixishPlaylistController::ApplyPlaybackSettings()
{
	/* restart_on_activate stays off for both playlist sources. OBS would
	 * otherwise stop the hidden preloaded source when it is deactivated,
	 * and restart it from frame zero when it is shown, which throws the
	 * warm decoder away. SetPlaylistVisible() restarts explicitly. */
	for (OBSSource *source : {&media, &mediaB}) {
		if (!*source)
			continue;

		OBSDataAutoRelease settings = obs_source_get_settings(source->Get());
		bool changed = false;

		if (obs_data_get_bool(settings, "restart_on_activate")) {
			obs_data_set_bool(settings, "restart_on_activate", false);
			changed = true;
		}
		if (obs_data_get_bool(settings, "clear_on_media_end")) {
			obs_data_set_bool(settings, "clear_on_media_end", false);
			changed = true;
		}
		if (obs_data_get_bool(settings, "looping")) {
			obs_data_set_bool(settings, "looping", false);
			changed = true;
		}
		if (obs_data_get_bool(settings, "close_when_inactive")) {
			obs_data_set_bool(settings, "close_when_inactive", false);
			changed = true;
		}

		if (changed)
			obs_source_update(source->Get(), settings);
	}
}

void MixishPlaylistController::StopIfHidden()
{
	obs_source_t *active = ActiveSource();
	if (active && !obs_source_showing(active))
		obs_source_media_stop(active);

	CancelPreload();
}

void MixishPlaylistController::OnMediaEnded(void *data, calldata_t *calldata)
{
	UNUSED_PARAMETER(calldata);

	auto *self = static_cast<MixishPlaylistController *>(data);
	if (!self)
		return;

	/* libobs emits this from the media thread. All source updates have to
	 * happen on the UI thread, so hand the work back to the event loop. */
	QMetaObject::invokeMethod(
		self, [self]() { self->HandleEnded(); }, Qt::QueuedConnection);
}

void MixishPlaylistController::OnMediaStarted(void *data, calldata_t *calldata)
{
	UNUSED_PARAMETER(calldata);

	auto *self = static_cast<MixishPlaylistController *>(data);
	if (!self)
		return;

	QMetaObject::invokeMethod(
		self, [self]() { self->HandleStarted(); }, Qt::QueuedConnection);
}

void MixishPlaylistController::HandleEnded()
{
	if (!ActiveSource() || handlingEnd)
		return;

	if (!continuous) {
		emit Changed();
		SavePosition();
		return;
	}

	gapStartNs = os_gettime_ns();
	gapFromEnd = true;
	gapFromName = (current >= 0 && current < items.size()) ? ItemLabel(items[current])
							       : QString();
	++gapToken;

	emit Changed();

	/* Gapless: the next item is already decoded in the idle source, so the
	 * swap touches only that source - no obs_source_update on the one that
	 * just ended. Doing it here instead of in a deferred call keeps the
	 * boundary to this handler's own work. */
	if (SwapFromPreload())
		return;

	handlingEnd = true;

	/* Direct switch: let the media thread finish its end-of-file cleanup
	 * before the next obs_source_update. The frame that ended stays on
	 * screen because the media source runs with clear_on_media_end=false. */
	QTimer::singleShot(0, this, [this]() { AdvanceAfterEnd(); });
}

void MixishPlaylistController::HandleStarted()
{
	if (!ActiveSource())
		return;

	/* Do not cache the source duration here. media_started is emitted
	 * before the media thread necessarily reports the new file's duration,
	 * so a fast file switch can briefly return the previous file's value.
	 * Durations come from #EXTINF or the background probe. */

	if (gapStartNs > 0) {
		const double milliseconds = double(os_gettime_ns() - gapStartNs) / 1000000.0;
		gapStartNs = 0;
		gapToken++;
		lastGapMs = milliseconds;

		if (current >= 0 && current < items.size()) {
			blog(LOG_INFO, "Mixish playlist: %s %.1f ms (%s -> %s)",
			     gapFromEnd ? "auto-advance gap" : "switch start gap", milliseconds,
			     gapFromName.toUtf8().constData(), ItemLabel(items[current]).toUtf8().constData());
		} else {
			blog(LOG_INFO, "Mixish playlist: %s %.1f ms",
			     gapFromEnd ? "auto-advance gap" : "switch start gap", milliseconds);
		}

		gapFromName.clear();
		gapFromEnd = false;

		emit GapMeasured(milliseconds);
		if (manager)
			manager->ControllerChanged();
	}

	emit Changed();
}

void MixishPlaylistController::AdvanceAfterEnd()
{
	handlingEnd = false;

	/* Gapless advance: the next item is already decoded and parked on its
	 * first frame in the idle source, so the change is a visibility and
	 * mute swap instead of a file open. */
	if (SwapFromPreload())
		return;

	int next = current;
	while ((next = NextValidIndex(next)) >= 0) {
		if (SwitchTo(next, true))
			return;
	}

	if (looping) {
		const int first = FirstValidIndex();
		if (first >= 0 && SwitchTo(first, true))
			return;
	}

	blog(LOG_INFO, "Mixish playlist: end of queue");
	gapStartNs = 0;
	gapFromEnd = false;
	gapFromName.clear();
	++gapToken;
	SavePosition();
	emit Changed();
}

int MixishPlaylistController::FirstValidIndex() const
{
	for (int i = 0; i < items.size(); ++i) {
		if (items[i].enabled && !items[i].missing && PathAvailable(items[i]))
			return i;
	}
	return -1;
}

int MixishPlaylistController::NextValidIndex(int from) const
{
	for (int i = from + 1; i < items.size(); ++i) {
		if (items[i].enabled && !items[i].missing && PathAvailable(items[i]))
			return i;
	}
	return -1;
}

int MixishPlaylistController::PreviousValidIndex(int from) const
{
	for (int i = from - 1; i >= 0; --i) {
		if (items[i].enabled && !items[i].missing && PathAvailable(items[i]))
			return i;
	}
	return -1;
}

void MixishPlaylistController::PlayIndex(int index, bool autoPlay)
{
	if (index < 0 || index >= items.size())
		return;

	if (index == current && autoPlay) {
		Restart();
		return;
	}

	SwitchTo(index, autoPlay);
}

void MixishPlaylistController::PlayNext()
{
	int next = current;
	if (current < 0) {
		next = FirstValidIndex();
		if (next >= 0)
			SwitchTo(next, true);
		return;
	}

	while ((next = NextValidIndex(next)) >= 0) {
		if (SwitchTo(next, true))
			return;
	}

	if (looping) {
		const int first = FirstValidIndex();
		if (first >= 0)
			SwitchTo(first, true);
	}
}

void MixishPlaylistController::PlayPrevious()
{
	if (current < 0) {
		const int first = FirstValidIndex();
		if (first >= 0)
			SwitchTo(first, true);
		return;
	}

	int previous = current;
	while ((previous = PreviousValidIndex(previous)) >= 0) {
		if (SwitchTo(previous, true))
			return;
	}
}

void MixishPlaylistController::PlayFirst()
{
	const int first = FirstValidIndex();
	if (first >= 0)
		SwitchTo(first, true);
}

void MixishPlaylistController::PlayPause()
{
	obs_source_t *active = ActiveSource();
	if (!active)
		return;

	switch (obs_source_media_get_state(active)) {
	case OBS_MEDIA_STATE_PLAYING:
		obs_source_media_play_pause(active, true);
		break;
	case OBS_MEDIA_STATE_PAUSED:
		obs_source_media_play_pause(active, false);
		break;
	case OBS_MEDIA_STATE_STOPPED:
	case OBS_MEDIA_STATE_ENDED:
	case OBS_MEDIA_STATE_NONE:
		Restart();
		break;
	}
}

void MixishPlaylistController::Restart()
{
	obs_source_t *active = ActiveSource();
	if (!active)
		return;

	CancelPreload();

	if (current < 0 || current >= items.size()) {
		const int first = FirstValidIndex();
		if (first < 0)
			return;
		current = first;
		emit CurrentChanged(current);
	}

	gapStartNs = os_gettime_ns();
	gapFromEnd = false;
	gapFromName = ItemLabel(items[current]);
	const int token = ++gapToken;
	QTimer::singleShot(30000, this, [this, token]() {
		if (gapToken == token) {
			gapStartNs = 0;
			gapFromEnd = false;
			gapFromName.clear();
		}
	});

	obs_source_media_restart(active);
	emit Changed();
	SavePosition();
	SchedulePreload();
}

bool MixishPlaylistController::SwitchTo(int index, bool autoPlay)
{
	obs_source_t *active = ActiveSource();
	if (!active || index < 0 || index >= items.size())
		return false;

	MixishPlaylistItem &item = items[index];
	if (!item.enabled)
		return false;

	if (!PathAvailable(item)) {
		if (!item.missing) {
			item.missing = true;
			blog(LOG_WARNING, "Mixish playlist: missing file '%s'",
			     item.path.toUtf8().constData());
			if (manager)
				manager->ControllerChanged();
		}
		return false;
	}

	if (item.missing)
		item.missing = false;

	/* Every switch starts a new stream attempt, so a pending error check
	 * from the previous item must not apply to this one. */
	item.streamError = false;
	const int checkToken = ++streamToken;

	/* An explicit switch uses the active source directly and drops any
	 * preload that was prepared for the old position. */
	CancelPreload();

	if (autoPlay && gapStartNs == 0) {
		gapStartNs = os_gettime_ns();
		gapFromEnd = false;
		if (current >= 0 && current < items.size())
			gapFromName = ItemLabel(items[current]);
		const int token = ++gapToken;
		QTimer::singleShot(30000, this, [this, token]() {
			if (gapToken == token) {
				gapStartNs = 0;
				gapFromEnd = false;
				gapFromName.clear();
			}
		});
	}

	current = index;

	ApplySourceSettings(active, item);

	if (autoPlay) {
		const obs_media_state state = obs_source_media_get_state(active);
		if (state == OBS_MEDIA_STATE_PAUSED)
			obs_source_media_play_pause(active, false);
		else if (state != OBS_MEDIA_STATE_PLAYING)
			obs_source_media_restart(active);
	}

	if (autoPlay && item.stream) {
		const QString streamPath = item.path;
		QTimer::singleShot(2500, this, [this, checkToken, index, streamPath]() {
			if (streamToken != checkToken || index < 0 || index >= items.size())
				return;
			MixishPlaylistItem &streamItem = items[index];
			if (!streamItem.stream || streamItem.path != streamPath ||
			    streamItem.streamError)
				return;

			/* Neither media_started nor the media state separates a dead
			 * HLS endpoint from a working one: ffmpeg_source switches to
			 * PLAYING before the media thread has opened anything, it emits
			 * media_started even when the open failed, and it never reports
			 * OBS_MEDIA_STATE_ERROR. Arriving data is the only honest
			 * signal: video from the source width, audio from its audio
			 * timestamp. Both are required to be absent, so an audio-only
			 * HLS stream (which never has a video size) is not reported as
			 * an error while it plays. */
			obs_source_t *checked = ActiveSource();
			if (checked && (obs_source_get_width(checked) > 0 ||
					obs_source_get_audio_timestamp(checked) > 0))
				return;

			streamItem.streamError = true;
			blog(LOG_WARNING, "Mixish playlist: stream error for '%s'",
			     streamPath.toUtf8().constData());
			emit Changed();
			if (manager)
				manager->ControllerChanged();
		});
	}

	emit CurrentChanged(index);
	emit Changed();

	if (autoPlay)
		SchedulePreload();

	if (manager)
		manager->ControllerChanged();

	return true;
}

void MixishPlaylistController::SetContinuous(bool value)
{
	if (continuous == value)
		return;

	continuous = value;
	emit Changed();
	SavePosition();
}

void MixishPlaylistController::SetLooping(bool value)
{
	if (looping == value)
		return;

	looping = value;
	emit Changed();
	SavePosition();
}

void MixishPlaylistController::SetAutoFirst(bool value)
{
	if (autoFirst == value)
		return;

	autoFirst = value;
	emit Changed();
	SavePosition();
}

void MixishPlaylistController::AddItems(const QVector<MixishPlaylistItem> &newItems)
{
	if (newItems.isEmpty())
		return;

	items += newItems;

	if (current < 0) {
		current = FirstValidIndex();
		if (current >= 0)
			RestoreCurrent(playlistVisible);
	}

	emit Changed();
	if (manager)
		manager->QueueEdited(this);
}

void MixishPlaylistController::RemoveItems(const QVector<int> &indexes)
{
	if (!ActiveSource() || indexes.isEmpty())
		return;

	CancelPreload();

	QVector<int> sorted;
	for (int index : indexes) {
		if (index >= 0 && index < items.size() && !sorted.contains(index))
			sorted.push_back(index);
	}
	if (sorted.isEmpty())
		return;

	std::sort(sorted.begin(), sorted.end(), std::greater<int>());

	const int oldCurrent = current;
	int anchor = current;
	bool currentRemoved = false;

	for (int index : sorted) {
		if (index == oldCurrent)
			currentRemoved = true;
		else if (current >= 0 && index < current)
			--anchor;

		items.removeAt(index);
	}

	handlingEnd = false;
	gapStartNs = 0;
	gapFromEnd = false;
	gapFromName.clear();
	++gapToken;

	if (items.isEmpty()) {
		current = -1;
		if (media)
			obs_source_media_stop(media.Get());
		if (mediaB)
			obs_source_media_stop(mediaB.Get());
	} else {
		int candidate = -1;
		const int start = qBound(0, anchor, items.size() - 1);
		for (int i = start; i < items.size(); ++i) {
			if (items[i].enabled && !items[i].missing && PathAvailable(items[i])) {
				candidate = i;
				break;
			}
		}
		if (candidate < 0) {
			for (int i = start - 1; i >= 0; --i) {
				if (items[i].enabled && !items[i].missing && PathAvailable(items[i])) {
					candidate = i;
					break;
				}
			}
		}

		current = candidate;
		if (currentRemoved) {
			obs_source_t *active = ActiveSource();
			if (active)
				obs_source_media_stop(active);
		}
		if (current >= 0)
			RestoreCurrent(currentRemoved && playlistVisible);
	}

	emit Changed();
	if (manager)
		manager->QueueEdited(this);
}

void MixishPlaylistController::MoveItem(int from, int to)
{
	if (from < 0 || from >= items.size() || to < 0 || to >= items.size() || from == to)
		return;

	items.move(from, to);

	if (current == from)
		current = to;
	else if (from < current && to >= current)
		--current;
	else if (from > current && to <= current)
		++current;

	emit CurrentChanged(current);
	emit Changed();
	if (manager)
		manager->QueueEdited(this);
}

void MixishPlaylistController::ReorderItems(const QVector<int> &order)
{
	const int count = items.size();
	if (order.size() != count || count == 0)
		return;

	QVector<bool> seen(count, false);
	bool identity = true;
	for (int i = 0; i < order.size(); ++i) {
		const int old = order[i];
		if (old < 0 || old >= count || seen[old])
			return;
		seen[old] = true;
		if (old != i)
			identity = false;
	}
	if (identity)
		return;

	QVector<MixishPlaylistItem> reordered;
	reordered.reserve(count);
	for (int old : order)
		reordered.push_back(items[old]);
	items = reordered;

	if (current >= 0 && current < count)
		current = order.indexOf(current);

	/* The preload state refers to old positions, so drop it and let the
	 * normal scheduling prepare the new next item. Nothing is restarted:
	 * the playing source keeps its file. */
	CancelPreload();

	emit CurrentChanged(current);
	emit Changed();
	if (manager)
		manager->QueueEdited(this);
	if (playlistVisible)
		SchedulePreload();
}

void MixishPlaylistController::ClearItems()
{
	if (items.isEmpty())
		return;

	CancelPreload();
	items.clear();
	current = -1;

	handlingEnd = false;
	gapStartNs = 0;
	gapFromEnd = false;
	gapFromName.clear();
	++gapToken;

	if (media)
		obs_source_media_stop(media.Get());
	if (mediaB)
		obs_source_media_stop(mediaB.Get());

	emit CurrentChanged(-1);
	emit Changed();
	if (manager)
		manager->QueueEdited(this);
}

void MixishPlaylistController::ReplaceItem(int index, const MixishPlaylistItem &item)
{
	if (index < 0 || index >= items.size())
		return;

	items[index] = item;
	items[index].streamError = false;
	++streamToken;

	obs_source_t *active = ActiveSource();
	if (index == current && active) {
		if (obs_source_showing(active))
			SwitchTo(index, true);
		else
			SwitchTo(index, false);
	}

	emit Changed();
	if (manager)
		manager->QueueEdited(this);
}

void MixishPlaylistController::SetItemDuration(int index, double seconds)
{
	if (index < 0 || index >= items.size())
		return;

	items[index].duration = seconds;
}

void MixishPlaylistController::SetMissing(int index, bool missing)
{
	if (index < 0 || index >= items.size() || items[index].missing == missing)
		return;

	items[index].missing = missing;
	emit Changed();
	if (manager)
		manager->ControllerChanged();
}

void MixishPlaylistController::SavePosition()
{
	if (manager)
		manager->ControllerChanged();
}

void MixishPlaylistController::Save(obs_data_t *data) const
{
	if (!data)
		return;

	obs_data_set_string(data, "scene_uuid", sceneUuid.toUtf8().constData());
	obs_data_set_string(data, "media_uuid", mediaUuid.toUtf8().constData());
	obs_data_set_int(data, "current", current);
	obs_data_set_bool(data, "continuous", continuous);
	obs_data_set_bool(data, "looping", looping);
	obs_data_set_bool(data, "auto_first", autoFirst);
	if (lastGapMs >= 0.0)
		obs_data_set_double(data, "last_gap_ms", lastGapMs);

	OBSDataArrayAutoRelease list = obs_data_array_create();
	for (const MixishPlaylistItem &item : items) {
		OBSDataAutoRelease itemData = obs_data_create();
		obs_data_set_string(itemData, "path", item.path.toUtf8().constData());
		obs_data_set_string(itemData, "name", item.name.toUtf8().constData());
		obs_data_set_bool(itemData, "enabled", item.enabled);
		obs_data_set_bool(itemData, "stream", item.stream);
		if (item.duration >= 0.0)
			obs_data_set_double(itemData, "duration", item.duration);
		obs_data_array_push_back(list, itemData);
	}

	obs_data_set_array(data, "items", list);
}

void MixishPlaylistController::Load(obs_data_t *data)
{
	if (!data)
		return;

	current = int(obs_data_get_int(data, "current"));
	if (current < 0 || current >= items.size())
		current = items.isEmpty() ? -1 : 0;

	continuous = obs_data_has_user_value(data, "continuous")
			     ? obs_data_get_bool(data, "continuous")
			     : true;

	looping = obs_data_has_user_value(data, "looping")
			  ? obs_data_get_bool(data, "looping")
			  : false;

	autoFirst = obs_data_has_user_value(data, "auto_first")
			    ? obs_data_get_bool(data, "auto_first")
			    : false;

	lastGapMs = obs_data_has_user_value(data, "last_gap_ms")
			    ? obs_data_get_double(data, "last_gap_ms")
			    : -1.0;
}

void MixishPlaylistController::RestoreCurrent(bool autoPlay)
{
	obs_source_t *active = ActiveSource();
	if (!active || items.isEmpty())
		return;

	ApplyPlaybackSettings();

	if (current < 0 || current >= items.size() || !items[current].enabled ||
	    !PathAvailable(items[current])) {
		current = FirstValidIndex();
		if (current < 0) {
			emit Changed();
			return;
		}
	}

	if (autoPlay) {
		SwitchTo(current, true);
		return;
	}

	/* OBS restores the media source's last local_file with the scene
	 * collection. Only touch the source if the queue points somewhere
	 * else, so opening a collection does not restart playback. */
	bool matches = false;
	if (active) {
		OBSDataAutoRelease settings = obs_source_get_settings(active);
		const char *file = obs_data_get_string(settings, "local_file");
		const bool local = obs_data_get_bool(settings, "is_local_file");
		matches = local && file && items[current].path == QString::fromUtf8(file);
	}

	if (!matches)
		SwitchTo(current, false);

	emit CurrentChanged(current);
	emit Changed();
}

void MixishPlaylistController::Stop()
{
	CancelPreload();

	if (media)
		obs_source_media_stop(media.Get());
	if (mediaB)
		obs_source_media_stop(mediaB.Get());

	SavePosition();
}

void MixishPlaylistController::ApplySourceSettings(obs_source_t *source,
						   const MixishPlaylistItem &item)
{
	if (!source)
		return;

	OBSDataAutoRelease settings = obs_source_get_settings(source);
	obs_data_set_bool(settings, "looping", false);
	obs_data_set_bool(settings, "clear_on_media_end", false);
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_data_set_bool(settings, "close_when_inactive", false);

	if (PathIsRemote(item.path)) {
		obs_data_set_bool(settings, "is_local_file", false);
		obs_data_set_string(settings, "input", item.path.toUtf8().constData());
		obs_data_set_string(settings, "input_format", "");
	} else {
		obs_data_set_bool(settings, "is_local_file", true);
		obs_data_set_string(settings, "local_file", item.path.toUtf8().constData());
		/* A local HLS playlist is a file, but FFmpeg still has to detect
		 * the container itself. */
		if (item.stream)
			obs_data_set_string(settings, "input_format", "");
	}

	obs_source_update(source, settings);
}

int MixishPlaylistController::NextPreloadIndex() const
{
	if (!mediaB || items.isEmpty())
		return -1;

	int next = NextValidIndex(current);
	if (next < 0 && looping)
		next = FirstValidIndex();
	if (next < 0 || next == current)
		return -1;

	/* Streams have no known length and open slowly, so they keep the
	 * direct switch path. */
	if (items[next].stream || items[next].path.isEmpty())
		return -1;

	return next;
}

void MixishPlaylistController::CancelPreload()
{
	++preloadToken;
	if (preloadTimer)
		preloadTimer->stop();
	preloadIndex = -1;
	preloadedIndex = -1;
	preloading = false;
}

void MixishPlaylistController::SchedulePreload()
{
	if (preloadTimer)
		preloadTimer->stop();
	preloadIndex = -1;
	preloadedIndex = -1;
	preloading = false;
	++preloadToken;

	if (!mediaB || !playlistVisible || !continuous || items.isEmpty())
		return;
	if (current < 0 || current >= items.size())
		return;

	const int next = NextPreloadIndex();
	if (next < 0)
		return;

	/* Preloading needs a known length: the timer has to fire before the
	 * current item ends. */
	const double duration = items[current].duration;
	if (duration < kPreloadMinDuration)
		return;

	preloadIndex = next;
	const double delay = duration - kPreloadSeconds;
	if (preloadTimer) {
		preloadTimer->start(int(std::max(0.0, delay) * 1000.0));
		blog(LOG_DEBUG, "Mixish playlist: preloading '%s' in %.0f ms",
		     ItemLabel(items[next]).toUtf8().constData(), delay * 1000.0);
	}
}

void MixishPlaylistController::StartPreload()
{
	if (preloadIndex < 0 || preloadIndex >= items.size())
		return;

	obs_source_t *idle = IdleSource();
	if (!idle) {
		preloadIndex = -1;
		return;
	}

	const int index = preloadIndex;
	const int token = ++preloadToken;
	preloadIndex = -1;
	preloadedIndex = -1;
	preloading = true;

	/* The idle source stays hidden and muted while it decodes. */
	SetSourceVisible(idle, false);
	SetSourceAudible(idle, false);
	ApplySourceSettings(idle, items[index]);
	obs_source_media_restart(idle);

	/* Park it on its first decoded frame: once the source reports a frame
	 * size (or audio) the decoder is open, so pausing keeps the file ready
	 * without playing it ahead of the boundary. */
	const int64_t preloadStartNs = os_gettime_ns();
	auto *poll = new QTimer(this);
	poll->setInterval(5);
	connect(poll, &QTimer::timeout, this, [this, poll, token, index, preloadStartNs]() {
		if (token != preloadToken) {
			poll->stop();
			poll->deleteLater();
			return;
		}

		obs_source_t *source = IdleSource();
		if (!source || index < 0 || index >= items.size()) {
			poll->stop();
			poll->deleteLater();
			preloading = false;
			return;
		}

		/* The frame size is cached from the previous file until the new
		 * one decodes, so wait for at least one frame time before trusting
		 * it: parking later than that would skip content. */
		if (os_gettime_ns() - preloadStartNs < 40000000)
			return;
		if (obs_source_get_width(source) == 0 &&
		    obs_source_get_audio_timestamp(source) == 0)
			return;

		obs_source_media_play_pause(source, true);
		preloadedIndex = index;
		preloading = false;
		poll->stop();
		poll->deleteLater();

		blog(LOG_INFO, "Mixish playlist: preloaded '%s' for gapless switch",
		     ItemLabel(items[index]).toUtf8().constData());

		/* Set the parked source going just before the boundary, still
		 * hidden and muted: the media thread is already producing frames
		 * by the time the boundary swap happens. */
		const int preRollMs =
			int(std::max(0.0, kPreloadSeconds - kPreRollSeconds) * 1000.0);
		QTimer::singleShot(preRollMs, this, [this, token, index]() {
			if (token != preloadToken || preloadedIndex != index)
				return;

			obs_source_t *source = IdleSource();
			if (!source || index < 0 || index >= items.size())
				return;
			if (obs_source_media_get_state(source) != OBS_MEDIA_STATE_PAUSED)
				return;

			obs_source_media_play_pause(source, false);
		});
	});
	poll->start();

	/* Do not wait forever for a source that never reports a frame; the
	 * queue then falls back to a direct switch. */
	QTimer::singleShot(1500, this, [this, token, poll]() {
		if (token != preloadToken || !preloading)
			return;

		poll->stop();
		poll->deleteLater();
		preloading = false;
		preloadedIndex = -1;
		blog(LOG_WARNING, "Mixish playlist: preload timed out, direct switch next");
	});
}

bool MixishPlaylistController::SwapFromPreload()
{
	if (preloadedIndex < 0 || preloadedIndex >= items.size())
		return false;

	obs_source_t *outgoing = ActiveSource();
	obs_source_t *incoming = IdleSource();
	if (!outgoing || !incoming || incoming == outgoing)
		return false;

	const int index = preloadedIndex;
	preloadedIndex = -1;
	preloadIndex = -1;
	preloading = false;
	++preloadToken;
	handlingEnd = false;

	/* Stop listening to the outgoing source before it is stopped, so its
	 * own end-of-file signal cannot advance the queue a second time. */
	DetachSignals();

	/* Visibility and mute change in one step: the incoming source is
	 * already parked on its first frame and resumes immediately. */
	/* If the pre-roll already started the decoder this call is a no-op for
	 * playback; otherwise it starts it now. */
	const bool wasPlaying = obs_source_media_get_state(incoming) == OBS_MEDIA_STATE_PLAYING;

	SetSourceVisible(outgoing, false);
	SetSourceAudible(outgoing, false);
	SetSourceVisible(incoming, true);
	SetSourceAudible(incoming, true);

	activeSecondary = !activeSecondary;
	current = index;

	ConnectMedia();
	if (!wasPlaying)
		obs_source_media_play_pause(incoming, false);
	obs_source_media_stop(outgoing);

	/* Report the boundary here: with a pre-rolled item the end->start gap
	 * is this handoff, and media_started fired before the item ended. */
	if (gapStartNs > 0) {
		const double milliseconds = double(os_gettime_ns() - gapStartNs) / 1000000.0;
		gapStartNs = 0;
		++gapToken;
		lastGapMs = milliseconds;

		blog(LOG_INFO, "Mixish playlist: gapless boundary %.1f ms (%s -> %s)", milliseconds,
		     gapFromName.toUtf8().constData(), ItemLabel(items[current]).toUtf8().constData());

		gapFromName.clear();
		gapFromEnd = false;

		emit GapMeasured(milliseconds);
		if (manager)
			manager->ControllerChanged();
	}

	emit CurrentChanged(current);
	emit Changed();
	SavePosition();
	SchedulePreload();

	return true;
}
