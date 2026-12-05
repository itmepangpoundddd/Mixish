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

/* Headless Title check.
 *
 * Set MIXISH_TITLE_SELFTEST to a file path to run it. It creates a real Title
 * input and input scene, drives MixishTitleEditor the same way the properties
 * panel does (widget value -> ApplyLive), verifies the private settings, the
 * layout geometry and Restore Defaults / Cancel, measures the live-edit
 * latency, writes the report to that path and quits. Without the variable it
 * does nothing, so a normal start is unaffected. Driven by
 * tools/mixish_title/run_title_selftest.ps1. */
namespace MixishTitleSelfTest {
void MaybeRun(MixishSwitcher *switcher);
} // namespace MixishTitleSelfTest
