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

#include <QObject>
#include <QString>

enum obs_frontend_event;

class MixishSwitcher;
class OBSBasic;

/* Instant replay on top of OBS's replay buffer output.
 *
 * The ring buffer, its encoder and the remux after saving all belong to OBS;
 * this class only drives the frontend API, keeps the path of the last saved
 * file and applies the Mixish buffer-length presets. Saving never touches the
 * playlist: callers decide what to do with LastFile(). */
class MixishReplayController : public QObject {
	Q_OBJECT

public:
	MixishReplayController(MixishSwitcher *switcher, OBSBasic *main);
	~MixishReplayController() override;

	/* True while the buffer is running and a replay can be saved. */
	bool IsActive() const;
	bool IsSaving() const { return saving; }
	/* False when the output profile has no replay buffer configured. */
	bool IsAvailable() const { return available; }

	int LengthSeconds() const { return lengthSeconds; }
	const QString &LastFile() const { return lastFile; }
	bool HasLastFile() const { return !lastFile.isEmpty(); }

	void Start();
	void Stop();
	void Save();
	/* Applies a buffer length to the current profile. OBS reads the value
	 * when it creates the replay output, so a running buffer is restarted
	 * automatically and the new length takes effect immediately. */
	void SetLengthSeconds(int seconds);

signals:
	void Changed();
	void Saved(const QString &path);

private:
	static void FrontendEvent(enum obs_frontend_event event, void *data);

	void HandleFrontendEvent(int event);
	void LoadLength();
	void RefreshLastFile();

	MixishSwitcher *switcher = nullptr;
	OBSBasic *main = nullptr;

	QString lastFile;
	int lengthSeconds = 20;
	bool saving = false;
	bool available = true;
	bool restartPending = false;
};
