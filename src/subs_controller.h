// Copyright (c) 2013, Thomas Goyne <plorkyeran@aegisub.org>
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

#pragma once

#include <libaegisub/fs.h>
#include <libaegisub/signal.h>

#include <boost/container/list.hpp>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <wx/string.h>
#include <wx/timer.h>

class AssFile;
class DiskSync;
class SelectionController;
namespace agi {
	namespace dispatch {
		class Queue;
	}
	struct Context;
}
struct AssFileCommit;
struct ProjectProperties;

class SubsController : private agi::signal::ConnectionScope {
	agi::Context *context;
	agi::signal::Connection undo_connection;
	agi::signal::Connection active_line_connection;
	agi::signal::Connection selection_connection;
	agi::signal::Connection text_selection_connection;

	struct UndoInfo;
	boost::container::list<UndoInfo> undo_stack;
	boost::container::list<UndoInfo> redo_stack;

	/// Revision counter for undo coalescing and modified state tracking
	int commit_id = 0;
	/// Last saved version of this file
	int saved_commit_id = 0;
	/// Last version which the user saved. Later edits don't join its undo step.
	int split_commit_id = 0;
	/// Last autosaved version of this file
	int autosaved_commit_id = 0;
	/// Version to use for the next commit
	/// Needed to handle Save -> Undo -> Edit, which would result in the file
	/// being marked unmodified if we reused commit IDs
	int next_commit_id = 1;

	/// Timer for triggering autosaves
	wxTimer autosave_timer;

	/// Queue which autosaves are performed on
	std::unique_ptr<agi::dispatch::Queue> autosave_queue;

	/// Commit ids of the versions which there are copies of. Only used on the autosave queue.
	std::set<int> kept_versions;

	/// Saves and loads the open file when it changes
	std::unique_ptr<DiskSync> sync;

	/// The version which was last loaded from or saved to disk, used to find
	/// out what another program changed
	std::unique_ptr<UndoInfo> synced;

	/// Charset which the open file was opened with
	std::string charset;

	/// Has the script been edited since it was last loaded from disk?
	bool edited = false;
	/// Has the script been edited since it was opened?
	bool ever_edited = false;
	/// Is undo, redo or a version from disk being applied?
	bool applying = false;
	/// Is the script being closed, so that nothing else can bring back a version?
	bool closing = false;
	/// Did writing a copy fail while closing?
	bool copy_failed = false;
	/// Is the open script a copy which has to be saved under a new name?
	bool is_copy = false;

	/// Expires with the controller, for callbacks from the autosave queue
	std::shared_ptr<bool> alive = std::make_shared<bool>();

	/// Paths of the video, audio, timecodes and keyframes when the script was opened
	std::vector<std::string> opened_media;

	/// A new file has been opened (filename)
	agi::signal::Signal<agi::fs::path> FileOpen;
	/// The file has been saved
	agi::signal::Signal<> FileSave;

	/// The filename of the currently open file, if any
	agi::fs::path filename;

	/// Set the filename, updating things like the MRU and last used path
	void SetFileName(agi::fs::path const& file);

	/// The script was edited, undone or redone
	void OnEdit();

	/// Move to the last step on the undo stack
	void ApplyLastStep();

	/// Remove the oldest steps if there are more than the limit
	void TrimUndoStack();

	/// Read a script from the contents of a file with the given name
	/// @return false if it isn't a valid script
	bool Parse(std::string const& data, agi::fs::path const& name, AssFile& file) const;

	/// Replace the open script as one undo step
	/// @return false if both are the same, so there was nothing to do
	bool ReplaceContents(AssFile& file, wxString const& description, bool from_disk);

	/// Keep a copy of a version which is about to be replaced, unless there already is one
	/// @param wait Wait until the copy is written, and show an error if that fails
	/// @return Was the copy written? Always true if not waiting.
	bool KeepVersion(UndoInfo const& version, bool wait);

	std::vector<std::string> GetMedia() const;

	/// Autosave the file if there have been any chances since the last autosave
	void AutoSave();

	void OnCommit(AssFileCommit c);
	void OnActiveLineChanged();
	void OnSelectionChanged();
	void OnTextSelectionChanged();

public:
	SubsController(agi::Context *context);
	~SubsController();

	/// Set the selection controller to use
	///
	/// Required due to that the selection controller is the subtitles grid, and
	/// so is created long after the subtitles controller
	void SetSelectionController(SelectionController *selection_controller);

	/// The file's path and filename if any, or platform-appropriate "untitled"
	agi::fs::path Filename() const;

	/// Does the file have unsaved changes?
	bool IsModified() const { return commit_id != saved_commit_id; };

	/// Is the open script currently being replaced with another version of it,
	/// rather than edited?
	bool IsApplying() const { return applying; }

	/// Should the user be told that there are unsaved changes? Leaves out ones
	/// which are about to be saved automatically.
	bool ShowModified() const;

	/// Would saving the open file do anything?
	bool NeedsSave() const;

	/// Is there a file on disk which the open script can be saved to and loaded from again?
	bool HasFile() const;

	/// @brief Load from a file
	/// @param file File name
	/// @param charset Character set of file
	/// @param copy Open the file without its name, so that it isn't overwritten
	ProjectProperties Load(agi::fs::path const& file, const char *charset, bool copy = false);

	/// Remember which media files are open now, after opening the script has opened the ones it uses
	void SetOpenedMedia();

	/// @brief Save to a file, replacing it if it exists
	/// @param file Path to save to
	/// @param encoding Encoding to use, or empty to let the writer decide (which usually means "App/Save Charset")
	void Save(agi::fs::path const& file, const char *encoding="");

	/// Save to the open file, unless another program has changed it and the user doesn't want to replace that
	void SaveOpenFile();

	/// Is this the open file?
	bool IsOpenFile(agi::fs::path const& file) const;

	/// Write the script to a file without changing anything else, for use after a crash
	void SaveRecovered(agi::fs::path const& file);

	/// Load the version on disk
	void Reload();

	/// Replace the open script with another version of it
	/// @throws agi::Exception if the file isn't a valid script
	void Restore(agi::fs::path const& file);

	/// Stop saving and loading for good
	void StopSync();

	/// Close the currently open file (i.e. open a new blank file)
	void Close();

	/// If there are unsaved changes, asl the user if they want to save them
	/// @param allow_cancel Let the user cancel the closing
	/// @return wxYES, wxNO or wxCANCEL (note: all three are true in a boolean context)
	int TryToClose(bool allow_cancel = true);

	/// A copy of the script which can be written on another thread
	struct Snapshot {
		int commit_id = 0;
		std::shared_ptr<AssFile> file;
	};
	Snapshot TakeSnapshot();

	/// The snapshot was saved to the open file
	/// @param explicitly Did the user ask for it?
	void OnSaved(Snapshot const& snapshot, bool explicitly);

	/// Replace the open script with a version which another program saved
	/// @param discard_edits Also do that if only unsaved edits are different
	/// @return false if it isn't a valid script
	bool LoadFromDisk(std::string const& data, bool discard_edits);
	/// Is this a valid script?
	bool CanLoad(std::string const& data) const;

	/// Folder for autosaves and replaced versions
	agi::fs::path AutosaveFolder() const;

	/// Get what would be written to a file with the given name. Can be called on any thread.
	static std::string Serialize(AssFile const& file, agi::fs::path const& name, agi::fs::path const& temp_folder, const char *encoding="");
	/// Keep a copy of a version which was never open in Aegisub. Can be called on any thread.
	static void KeepDiskVersion(agi::fs::path const& folder, agi::fs::path const& script, std::string const& data);
	static wxString FileInUseMessage(agi::fs::path const& file);

	/// Can the file be saved in its current format?
	bool CanSave() const;

	/// The file is about to be saved
	/// This signal is intended for adding metadata which is awkward or
	/// expensive to always keep up to date
	agi::signal::Signal<> UpdateProperties;

	DEFINE_SIGNAL_ADDERS(FileOpen, AddFileOpenListener)
	DEFINE_SIGNAL_ADDERS(FileSave, AddFileSaveListener)

	/// @brief Undo the last set of changes to the file
	void Undo();
	/// @brief Redo the last undone changes
	void Redo();
	/// Check if undo stack is empty
	bool IsUndoStackEmpty() const { return undo_stack.size() <= 1; };
	/// Check if redo stack is empty
	bool IsRedoStackEmpty() const { return redo_stack.empty(); };
	/// Get the description of the first undoable change
	wxString GetUndoDescription() const;
	/// Get the description of the first redoable change
	wxString GetRedoDescription() const;
};
