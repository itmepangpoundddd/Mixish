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

class MixishSwitcher;
class QString;

/* Headless Playlist queue check for drag-reorder and item status.
 *
 * Set MIXISH_PLAYLIST_SELFTEST to a file path to run it. It creates a real
 * playlist with four short media files, checks the queue status shown by
 * MixishPlaylistPanel, exercises the same order maths the drop handler uses,
 * applies reorders through MixishPlaylistController (including rejected bad
 * permutations and the current item following its file), measures reorder
 * latency, verifies the queue reached the scene collection module data, and
 * clears a second playlist. The report goes to that path and the app closes
 * through its main window. Without the variable it does nothing.
 * Driven by tools/mixish_playlist/run_playlist_selftest.ps1. */
namespace MixishPlaylistSelfTest {
void MaybeRun(MixishSwitcher *switcher);
} // namespace MixishPlaylistSelfTest
