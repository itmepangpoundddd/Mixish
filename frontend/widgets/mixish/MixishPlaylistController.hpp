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

#include <QObject>
#include <QString>
#include <QVector>

class MixishPlaylistManager;
class QTimer;

struct MixishPlaylistItem {
	QString path;
	QString name;
	bool enabled = true;
	bool missing = false;
	double duration = -1.0;
	/* HLS passthrough: the media source opens this path directly instead of
	 * the queue expanding it into segments. streamError is transient and
	 * never saved. */
	bool stream = false;
	bool streamError = false;
};

/* One Mixish playlist backed by two native OBS media sources.
 *
 * Gapless v2 keeps two media sources (A and B) in the playlist's hidden
 * scene. The active one is shown and audible, the idle one is hidden,
 * muted and preloaded with the next item while the current item plays.
 * At the end of an item the roles are swapped in one step: visibility and
 * mute change together and the preloaded source is resumed from the frame
 * it was parked on, so the decoder is already warm.
 *
 * Explicit switches (play, previous, next, restart) keep using the active
 * source directly; preloading is only used for automatic advance. */
class MixishPlaylistController : public QObject {
	Q_OBJECT

public:
	MixishPlaylistController(MixishPlaylistManager *manager, const QString &sceneUuid,
				 const QString &mediaUuid,
				 const QVector<MixishPlaylistItem> &items);
	~MixishPlaylistController() override;

	const QString &SceneUuid() const { return sceneUuid; }
	const QString &MediaUuid() const { return mediaUuid; }
	const QVector<MixishPlaylistItem> &Items() const { return items; }
	int CurrentIndex() const { return current; }
	bool Continuous() const { return continuous; }
	bool Looping() const { return looping; }
	bool AutoFirst() const { return autoFirst; }
	obs_source_t *MediaSource() const { return media.Get(); }
	obs_source_t *SecondarySource() const { return mediaB.Get(); }
	bool OwnsSource(obs_source_t *source) const;
	OBSScene Scene() const;
	QString SceneName() const;
	QString MediaSourceName() const;
	QString NextUpName() const;
	double LastGapMs() const { return lastGapMs; }

	void SetScene(OBSScene scene, obs_source_t *mediaSource,
		      obs_source_t *secondSource = nullptr);
	void PlayIndex(int index, bool autoPlay = true);
	void PlayNext();
	void PlayPrevious();
	void PlayFirst();
	void PlayPause();
	void Restart();
	void SetContinuous(bool value);
	void SetLooping(bool value);
	void SetAutoFirst(bool value);
	void AddItems(const QVector<MixishPlaylistItem> &newItems);
	void RemoveItems(const QVector<int> &indexes);
	void MoveItem(int from, int to);
	/* Drag & drop reorder. order[i] is the old index of the item that ends
	 * up at position i; anything that is not a full permutation is ignored,
	 * so a bad drop cannot duplicate or drop an item. The item that is on
	 * air keeps playing and the current index follows it. */
	void ReorderItems(const QVector<int> &order);
	void ClearItems();
	void ReplaceItem(int index, const MixishPlaylistItem &item);
	void SetItemDuration(int index, double seconds);
	void SetMissing(int index, bool missing);
	void SavePosition();
	void Save(obs_data_t *data) const;
	void Load(obs_data_t *data);
	void RestoreCurrent(bool autoPlay);
	void SetPlaylistVisible(bool visible);
	void StopIfHidden();
	void Stop();

signals:
	void Changed();
	void CurrentChanged(int index);
	void GapMeasured(double milliseconds);

private:
	friend class MixishPlaylistManager;

	obs_source_t *ActiveSource() const;
	obs_source_t *IdleSource() const;
	obs_sceneitem_t *FindItem(obs_source_t *source) const;
	void SetSourceVisible(obs_source_t *source, bool visible);
	void SetSourceAudible(obs_source_t *source, bool audible);
	void ApplySourceSettings(obs_source_t *source, const MixishPlaylistItem &item);
	void SchedulePreload();
	void CancelPreload();
	void StartPreload();
	bool SwapFromPreload();
	int NextPreloadIndex() const;

	void ConnectMedia();
	void DetachSignals();
	void DisconnectMedia();
	void ApplyPlaybackSettings();
	void HandleEnded();
	void HandleStarted();
	void AdvanceAfterEnd();
	bool SwitchTo(int index, bool autoPlay);
	int FirstValidIndex() const;
	int NextValidIndex(int from) const;
	int PreviousValidIndex(int from) const;
	static void OnMediaEnded(void *data, calldata_t *calldata);
	static void OnMediaStarted(void *data, calldata_t *calldata);

	MixishPlaylistManager *manager = nullptr;
	QString sceneUuid;
	QString mediaUuid;
	QVector<MixishPlaylistItem> items;
	OBSSource sceneSource;
	OBSSource media;
	OBSSource mediaB;
	signal_handler_t *mediaSignals = nullptr;
	/* The signals above are attached to the active source only; the flag
	 * says which one is on air. */
	bool activeSecondary = false;
	QTimer *preloadTimer = nullptr;
	int preloadIndex = -1;
	int preloadedIndex = -1;
	int preloadToken = 0;
	bool preloading = false;
	int current = -1;
	bool continuous = true;
	bool looping = false;
	bool autoFirst = false;
	bool playlistVisible = false;
	bool handlingEnd = false;
	double pendingSeek = -1.0;
	double lastGapMs = -1.0;
	int64_t gapStartNs = 0;
	int gapToken = 0;
	int streamToken = 0;
	QString gapFromName;
	bool gapFromEnd = false;
};
