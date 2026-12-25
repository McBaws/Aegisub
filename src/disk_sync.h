// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
//
// Aegisub Project http://www.aegisub.org/

/// @file disk_sync.h
/// @brief Keeping the open script and the file on disk the same

#pragma once

#include <libaegisub/disk_file.h>
#include <libaegisub/fs.h>
#include <libaegisub/signal.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <wx/string.h>
#include <wx/timer.h>

namespace agi { struct Context; }

/// Saves the open script after it's edited, and loads it again after another
/// program changes it. File access happens on another thread, as it can take
/// seconds on network drives and forever on disconnected ones.
///
/// If "Save and Reload Automatically" is off this only remembers what the file
/// looked like, and loads the file when asked to.
class DiskSync {
	using Clock = std::chrono::steady_clock;
	using Version = agi::disk_file::Version;
	using Contents = agi::disk_file::Contents;
	struct Job;

	enum class Problem {
		None,
		/// The file was deleted or moved
		Missing,
		/// The file was changed to something which isn't a script
		CantLoad,
		/// The file is in use, or the disk is full or can't be reached
		CantSave
	};

	agi::Context *c;
	agi::signal::Connection option_connection;
	wxTimer timer;

	agi::fs::path path;
	/// The last contents of the file which were also open in Aegisub, or empty
	/// if the open script isn't a file which can be saved again
	std::optional<Version> base;
	/// Contents from another program which can't be loaded yet
	std::optional<Contents> pending;
	/// Should loading the pending contents undo unsaved edits even if they're the only difference?
	bool discard_edits = false;
	/// Contents from another program which can't be loaded at all
	std::optional<Version> rejected;
	/// A change which hasn't been read yet, as it may still be in progress
	std::optional<agi::disk_file::Stamp> seen;

	/// What the other thread is currently doing
	std::shared_ptr<Job> job;

	Problem problem = Problem::None;
	Clock::duration retry_delay;
	std::optional<Clock::time_point> missing_since;
	std::optional<Clock::time_point> first_edit;
	std::optional<Clock::time_point> read_again;
	/// When a change from another program was last loaded
	std::optional<Clock::time_point> last_load;
	Clock::time_point last_edit;
	Clock::time_point next_check;
	/// Don't save automatically before this
	Clock::time_point next_save;

	bool save_requested = false;
	bool reload_requested = false;
	/// Has the file been replaced since it was opened?
	bool has_saved = false;
	bool finishing = false;
	/// Why the last save failed
	wxString error;

	wxString shown_status;
	bool shown_modified = false;

	void OnOptionChanged();
	void Tick();
	void Schedule();

	/// Start the next job if there is anything to do
	void StartNext();
	bool WantsSave(Clock::time_point now) const;
	void StartCheck();
	void StartRead(bool reload);
	void StartSave();
	template<typename Func> void Start(int type, Func&& func);

	/// Handle the result of the job if it's done
	/// @return Is there no job running now?
	bool Collect();
	void OnChecked(Job& job);
	void OnRead(Job& job);
	void OnSaved(Job& job);
	void OnMissing();
	void OnUnreachable();

	/// Load the pending change if it's safe to do so now
	void TryLoad();

	/// Forget about the job, and stop it from replacing the file if it hasn't yet
	void Abandon();
	/// Wait for the job, showing a window if it takes a while
	/// @return false if the user cancelled
	bool Wait(bool allow_cancel);

	/// Forget everything that was found out about the file since it was loaded
	void Reset();
	void ShowMessage(wxString const& message);
	wxString Status() const;
	void UpdateStatus();

public:
	DiskSync(agi::Context *c);
	~DiskSync();

	/// The open file has been opened or saved
	/// @param version Contents of the file, or empty if it can't be saved to
	/// @param saved Was it saved rather than opened?
	void SetFile(agi::fs::path const& path, std::optional<Version> version, bool saved = false);
	std::optional<Version> const& GetVersion() const { return base; }

	/// Is the open file saved and loaded automatically?
	bool Active() const;
	/// Is saving paused until the user saves explicitly?
	bool Paused() const { return problem == Problem::Missing || problem == Problem::CantLoad; }
	/// Should the user be told that there are unsaved changes?
	bool ShowModified() const;
	/// Has the file been saved since it was opened?
	bool HasSaved() const { return has_saved; }

	/// The script was edited
	void OnEdit();
	/// Save now, also if saving is paused
	void Save();
	/// Load the version on disk if it's not the same as the open one
	void Reload();
	/// Stop saving and loading
	void Stop();

	enum class Result {
		/// Everything is saved
		Saved,
		/// The file has been changed by another program and was left alone
		Changed,
		Failed,
		Cancelled
	};
	/// Save all changes and wait for that
	/// @param allow_cancel Let the user cancel if it takes a while
	/// @param force Also save if saving is paused
	Result Finish(bool allow_cancel, bool force = false);
	/// Why Finish failed, if it's known
	wxString const& GetError() const { return error; }
	/// Save things which aren't edits, such as the active line
	/// @return false if the user cancelled
	bool SaveProperties(bool allow_cancel);
};
