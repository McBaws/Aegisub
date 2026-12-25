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

#include "subs_controller.h"

#include "ass_attachment.h"
#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_info.h"
#include "ass_style.h"
#include "base_grid.h"
#include "compat.h"
#include "command/command.h"
#include "disk_sync.h"
#include "format.h"
#include "frame_main.h"
#include "include/aegisub/context.h"
#include "options.h"
#include "project.h"
#include "replaced_versions.h"
#include "selection_controller.h"
#include "subtitle_format.h"
#include "text_selection_controller.h"

#include <libaegisub/charset.h>
#include <libaegisub/disk_file.h>
#include <libaegisub/dispatch.h>
#include <libaegisub/format_path.h>
#include <libaegisub/fs.h>
#include <libaegisub/line_match.h>
#include <libaegisub/path.h>
#include <libaegisub/util.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <wx/msgdlg.h>
#include <wx/utils.h>

namespace {
	void autosave_timer_changed(wxTimer *timer) {
		int freq = OPT_GET("App/Auto/Save Every Seconds")->GetInt();
		if (freq > 0 && OPT_GET("App/Auto/Save")->GetBool())
			timer->Start(freq * 1000);
		else
			timer->Stop();
	}

	/// Copy everything but the row and fold, and return the type of what changed
	int update_line(AssDialogueBase& line, AssDialogueBase const& from) {
		int type = 0;
		auto update = [&](auto field, int field_type) {
			if (line.*field != from.*field)
				type |= field_type;
			line.*field = from.*field;
		};

		update(&AssDialogueBase::Comment, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Layer, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Margin, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Style, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Actor, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Effect, AssFile::COMMIT_DIAG_META);
		update(&AssDialogueBase::Start, AssFile::COMMIT_DIAG_TIME);
		update(&AssDialogueBase::End, AssFile::COMMIT_DIAG_TIME);
		update(&AssDialogueBase::Text, AssFile::COMMIT_DIAG_TEXT);
		// Visual tools keep data in here, and refresh when the text changes
		update(&AssDialogueBase::ExtradataIds, AssFile::COMMIT_DIAG_TEXT);
		return type;
	}

	std::string line_data(AssDialogueBase const& line) {
		return AssDialogue(line).GetEntryData();
	}

	template<typename Lines>
	std::vector<std::string> lines_data(Lines const& lines) {
		std::vector<std::string> data;
		for (auto const& line : lines)
			data.push_back(line_data(line));
		return data;
	}

	/// A file which can be used with the subtitle formats, as those only work with files
	struct TempFile {
		agi::fs::path path;

		TempFile(agi::fs::path const& folder, agi::fs::path const& name) {
			static std::atomic<int> count{0};
			path = folder / agi::format("aegisub-%d-%d%s", (int)wxGetProcessId(), (int)count++, name.extension().string());
		}

		~TempFile() {
			std::error_code ec;
			std::filesystem::remove(path, ec);
		}
	};

	void write_file(agi::fs::path const& path, std::string const& data) {
		std::ofstream stream(path, std::ios::binary);
		stream.write(data.data(), data.size());
		stream.close();
		if (!stream) throw agi::fs::WriteDenied(path);
	}

	const SubtitleFormat *get_writer(agi::fs::path const& path) {
		try {
			return SubtitleFormat::GetWriter(path);
		}
		catch (agi::Exception const&) {
			return nullptr;
		}
	}
}

struct SubsController::UndoInfo {
	wxString undo_description;
	int commit_id;

	std::vector<std::pair<std::string, std::string>> script_info;
	std::vector<AssStyle> styles;
	std::vector<AssDialogueBase> events;
	std::vector<AssAttachment> attachments;
	std::vector<ExtradataEntry> extradata;

	mutable std::vector<int> selection;
	int active_line_id = 0;
	int pos = 0, sel_start = 0, sel_end = 0;

	/// Is this what a file on disk contained?
	bool from_disk = false;

	UndoInfo(AssFile const& file, wxString const& d, int commit_id)
	: undo_description(d)
	, commit_id(commit_id)
	, attachments(file.Attachments)
	, extradata(file.Extradata)
	{
		script_info.reserve(file.Info.size());
		for (auto const& info : file.Info)
			script_info.emplace_back(info.Key(), info.Value());

		styles.reserve(file.Styles.size());
		styles.assign(file.Styles.begin(), file.Styles.end());

		events.reserve(file.Events.size());
		events.assign(file.Events.begin(), file.Events.end());
	}

	UndoInfo(const agi::Context *c, wxString const& d, int commit_id)
	: UndoInfo(*c->ass, d, commit_id)
	{
		UpdateActiveLine(c);
		UpdateSelection(c);
		UpdateTextSelection(c);
	}

	/// Get this version as a file, without extradata which no line uses
	std::shared_ptr<AssFile> ToFile() const {
		auto file = std::make_shared<AssFile>();
		for (auto const& info : script_info)
			file->Info.emplace_back(info.first, info.second);
		for (auto const& style : styles)
			file->Styles.push_back(*new AssStyle(style));
		for (auto const& event : events) {
			auto line = new AssDialogue(event);
			line->Fold = FoldInfo();
			file->Events.push_back(*line);
		}
		file->Attachments = attachments;
		file->Extradata = extradata;
		for (auto& entry : file->Extradata)
			entry.expiration_counter = EXTRADATA_EXPIRATION_LIMIT;
		file->CleanExtradata();
		return file;
	}

	/// Would saving both versions result in the same file, other than project data?
	bool IsSame(UndoInfo const& other) const {
		auto used_extradata = [](UndoInfo const& version) {
			std::set<uint32_t> ids;
			for (auto const& event : version.events)
				ids.insert(event.ExtradataIds.get().begin(), event.ExtradataIds.get().end());
			std::map<uint32_t, std::pair<std::string, std::string>> used;
			for (auto const& entry : version.extradata) {
				if (ids.count(entry.id))
					used.emplace(entry.id, std::pair(entry.key, entry.value));
			}
			return used;
		};

		return script_info == other.script_info
			&& std::equal(styles.begin(), styles.end(), other.styles.begin(), other.styles.end(),
				[](AssStyle const& a, AssStyle const& b) { return a.GetEntryData() == b.GetEntryData(); })
			&& std::equal(attachments.begin(), attachments.end(), other.attachments.begin(), other.attachments.end(),
				[](AssAttachment const& a, AssAttachment const& b) { return a.GetEntryData() == b.GetEntryData() && a.Group() == b.Group(); })
			&& lines_data(events) == lines_data(other.events)
			&& used_extradata(*this) == used_extradata(other);
	}

	/// Give lines which are also in the open version the same id as there, and select the same lines
	/// @param base Version which the changes in this version were made to
	void MatchLines(const agi::Context *c, std::vector<AssDialogueBase> const& base) {
		std::unordered_map<int, int> open_rows;
		std::vector<int> open_ids;
		for (auto const& line : c->ass->Events) {
			open_rows.emplace(line.Id, (int)open_ids.size());
			open_ids.push_back(line.Id);
		}

		// The open version has edits which this one doesn't have, so prefer
		// matching with the version from before both changes. Macros change the
		// ids of lines, so that can find lines which aren't open anymore.
		auto data = lines_data(events);
		auto base_rows = agi::MatchLines(lines_data(base), data);
		std::unordered_map<int, int> new_rows;
		for (size_t i = 0; i < events.size(); ++i) {
			if (base_rows[i] < 0 || !open_rows.count(base[base_rows[i]].Id)) continue;
			events[i].Id = base[base_rows[i]].Id;
			new_rows.emplace(events[i].Id, (int)i);
		}
		if (new_rows.size() != events.size()) {
			auto rows = agi::MatchLines(lines_data(c->ass->Events), data);
			for (size_t i = 0; i < events.size(); ++i) {
				if (rows[i] >= 0 && !new_rows.count(events[i].Id) && !new_rows.count(open_ids[rows[i]])) {
					events[i].Id = open_ids[rows[i]];
					new_rows.emplace(events[i].Id, (int)i);
				}
			}
		}

		UpdateSelection(c);
		UpdateTextSelection(c);
		selection.erase(std::remove_if(selection.begin(), selection.end(),
			[&](int id) { return !new_rows.count(id); }), selection.end());

		// If the active line was removed, use the one which is where it was
		auto active = c->selectionController->GetActiveLine();
		int open_row = active ? open_rows[active->Id] : 0;
		int row = open_row;
		for (int distance = 0; distance < (int)open_ids.size(); ++distance) {
			auto find = [&](int neighbour) {
				if (neighbour < 0 || neighbour >= (int)open_ids.size()) return false;
				auto it = new_rows.find(open_ids[neighbour]);
				if (it == new_rows.end()) return false;
				row = it->second + open_row - neighbour;
				return true;
			};
			if (find(open_row - distance) || find(open_row + distance)) break;
		}
		auto const& line = events[std::clamp(row, 0, (int)events.size() - 1)];
		active_line_id = line.Id;
		if (std::find(selection.begin(), selection.end(), active_line_id) == selection.end()) {
			// Keep the selection if the active line wasn't selected before
			if (!active || line.Id != active->Id) selection = {active_line_id};
		}

		int length = (int)line.Text.get().size();
		pos = std::min(pos, length);
		sel_start = std::min(sel_start, length);
		sel_end = std::min(sel_end, length);
	}

	/// Make the open file match this version, changing only what differs so
	/// that things which refer to unchanged lines don't have to start over
	void Apply(agi::Context *c) const {
		// Always recalculate folds, as they hold pointers to other lines. This
		// also keeps the type from being 0, which would be COMMIT_NEW.
		int type = AssFile::COMMIT_FOLD;

		// Keep removed lines and styles alive until after the commit is
		// complete since a bunch of stuff holds references to them
		AssFile old;
		old.Events.swap(c->ass->Events);

		std::vector<AssDialogue *> old_rows;
		std::unordered_map<int, AssDialogue *> old_lines;
		for (auto& line : old.Events) {
			old_rows.push_back(&line);
			old_lines.emplace(line.Id, &line);
		}

		// Macros replace the lines they change, which gives them new ids, so
		// also match lines which are only in one version if the row is the same
		std::unordered_set<int> new_ids;
		for (auto const& event : events)
			new_ids.insert(event.Id);
		for (size_t i = 0; i < std::min(events.size(), old_rows.size()); ++i) {
			if (!new_ids.count(old_rows[i]->Id))
				old_lines.emplace(events[i].Id, old_rows[i]);
		}

		sort(begin(selection), end(selection));

		AssDialogue *active_line = nullptr;
		Selection new_sel;
		int last_row = -1;

		for (auto const& event : events) {
			AssDialogue *line;
			auto it = old_lines.find(event.Id);
			if (it == old_lines.end()) {
				line = new AssDialogue(event);
				type |= AssFile::COMMIT_DIAG_ADDREM;
			}
			else {
				line = it->second;
				old_lines.erase(it);
				old.Events.erase(old.Events.iterator_to(*line));

				line->Id = event.Id;
				type |= update_line(*line, event);
				if (line->Row < last_row)
					type |= AssFile::COMMIT_ORDER;
				last_row = line->Row;
			}

			line->Fold = FoldInfo();
			c->ass->Events.push_back(*line);

			if (line->Id == active_line_id)
				active_line = line;
			if (binary_search(begin(selection), end(selection), line->Id))
				new_sel.insert(line);
		}
		if (!old.Events.empty())
			type |= AssFile::COMMIT_DIAG_ADDREM;

		if (!equal(begin(script_info), end(script_info), begin(c->ass->Info), end(c->ass->Info),
			[](auto const& a, AssInfo const& b) { return a.first == b.Key() && a.second == b.Value(); }))
		{
			c->ass->Info.clear();
			for (auto const& info : script_info)
				c->ass->Info.emplace_back(info.first, info.second);
			type |= AssFile::COMMIT_SCRIPTINFO;
		}

		if (!equal(begin(styles), end(styles), c->ass->Styles.begin(), c->ass->Styles.end(),
			[](AssStyle const& a, AssStyle const& b) { return a.GetEntryData() == b.GetEntryData(); }))
		{
			old.Styles.swap(c->ass->Styles);
			for (auto const& style : styles)
				c->ass->Styles.push_back(*new AssStyle(style));
			type |= AssFile::COMMIT_STYLES;
		}

		// The data is a flyweight, so equal attachments share the same string
		if (!equal(begin(attachments), end(attachments), begin(c->ass->Attachments), end(c->ass->Attachments),
			[](AssAttachment const& a, AssAttachment const& b) { return &a.GetEntryData() == &b.GetEntryData() && a.Group() == b.Group(); }))
		{
			c->ass->Attachments = attachments;
			type |= AssFile::COMMIT_ATTACHMENT;
		}

		c->ass->Extradata = extradata;
		// Never reuse ids, as other versions can have different entries for them
		for (auto const& entry : extradata)
			c->ass->next_extradata_id = std::max(c->ass->next_extradata_id, entry.id + 1);

		c->subsGrid->CommitInPlace([&] { c->ass->Commit("", type); }, !(type & AssFile::COMMIT_ORDER));
		c->selectionController->SetSelectionAndActive(std::move(new_sel), active_line);

		c->textSelectionController->SetInsertionPoint(pos);
		c->textSelectionController->SetSelection(sel_start, sel_end);
	}

	void UpdateActiveLine(const agi::Context *c) {
		auto line = c->selectionController->GetActiveLine();
		if (line)
			active_line_id = line->Id;
	}

	void UpdateSelection(const agi::Context *c) {
		auto const& sel = c->selectionController->GetSelectedSet();
		selection.clear();
		selection.reserve(sel.size());
		for (const auto diag : sel)
			selection.push_back(diag->Id);
	}

	void UpdateTextSelection(const agi::Context *c) {
		pos = c->textSelectionController->GetInsertionPoint();
		sel_start = c->textSelectionController->GetSelectionStart();
		sel_end = c->textSelectionController->GetSelectionEnd();
	}
};

SubsController::SubsController(agi::Context *context)
: context(context)
, undo_connection(context->ass->AddUndoManager(&SubsController::OnCommit, this))
, text_selection_connection(context->textSelectionController->AddSelectionListener(&SubsController::OnTextSelectionChanged, this))
, autosave_queue(agi::dispatch::Create())
, sync(std::make_unique<DiskSync>(context))
{
	autosave_timer_changed(&autosave_timer);
	BindConnection(OPT_SUB("App/Auto/Save", [this] { autosave_timer_changed(&autosave_timer); }));
	BindConnection(OPT_SUB("App/Auto/Save Every Seconds", [this] { autosave_timer_changed(&autosave_timer); }));
	autosave_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { AutoSave(); });
}

SubsController::~SubsController() {
	// Make sure there are no autosaves in progress
	autosave_queue->Sync([]{ });
}

void SubsController::SetSelectionController(SelectionController *selection_controller) {
	active_line_connection = selection_controller->AddActiveLineListener(&SubsController::OnActiveLineChanged, this);
	selection_connection = selection_controller->AddSelectionListener(&SubsController::OnSelectionChanged, this);
}

ProjectProperties SubsController::Load(agi::fs::path const& filename, const char *charset, bool copy) {
	AssFile temp;
	std::optional<agi::disk_file::Version> version;

	if (strcmp(charset, "binary") && get_writer(filename)) {
		// Parse the same data as the version is for, as the file could change
		// between reading it twice
		auto contents = agi::disk_file::Read(filename);
		if (!contents) throw agi::fs::FileNotFound(filename);
		TempFile file(config::path->Decode("?temp"), filename);
		write_file(file.path, contents->data);
		SubtitleFormat::GetReader(file.path, charset)->ReadFile(&temp, file.path, context->project->Timecodes(), charset);
		version = contents->version;
	}
	else
		SubtitleFormat::GetReader(filename, charset)->ReadFile(&temp, filename, context->project->Timecodes(), charset);

	context->ass->swap(temp);
	auto props = context->ass->Properties;

	this->charset = charset;
	is_copy = copy;
	if (copy) {
		this->filename.clear();
		// Linked files in it are relative to its folder
		context->path->SetToken("?script", filename.parent_path());
	}
	else
		SetFileName(filename);

	// Push the initial state of the file onto the undo stack
	undo_stack.clear();
	redo_stack.clear();
	autosaved_commit_id = saved_commit_id = split_commit_id = commit_id + 1;
	context->ass->Commit("", AssFile::COMMIT_NEW);
	undo_stack.back().from_disk = !copy;
	synced = std::make_unique<UndoInfo>(undo_stack.back());
	edited = ever_edited = false;
	sync->SetFile(this->filename, copy ? std::nullopt : version);

	// Save backup of file
	if (!copy && CanSave() && OPT_GET("App/Auto/Backup")->GetBool()) {
		auto path_str = OPT_GET("Path/Auto/Backup")->GetString();
		agi::fs::path path;
		if (path_str.empty())
			path = filename.parent_path();
		else
			path = context->path->Decode(path_str);
		agi::fs::CreateDirectory(path);
		agi::fs::Copy(filename, path/(filename.stem().string() + ".ORIGINAL" + filename.extension().string()));
	}

	FileOpen(this->filename);
	return props;
}

std::vector<std::string> SubsController::GetMedia() const {
	auto const& properties = context->ass->Properties;
	return {properties.video_file, properties.audio_file, properties.timecodes_file, properties.keyframes_file};
}

void SubsController::SetOpenedMedia() {
	opened_media = GetMedia();
}

std::string SubsController::Serialize(AssFile const& file, agi::fs::path const& name, agi::fs::path const& temp_folder, const char *encoding) {
	TempFile temp(temp_folder, name);
	SubtitleFormat::GetWriter(name)->WriteFile(&file, temp.path, 0, encoding);
	auto contents = agi::disk_file::Read(temp.path);
	if (!contents) throw agi::fs::FileNotFound(temp.path);
	return std::move(contents->data);
}

wxString SubsController::FileInUseMessage(agi::fs::path const& file) {
	return fmt_tl("Could not replace \"%s\". It may be open in another program or read-only.", file);
}

void SubsController::Save(agi::fs::path const& filename, const char *encoding) {
	if (!get_writer(filename))
		throw agi::InvalidInputException("Unknown file type.");

	// Have to set this now for the sake of things that want to save paths
	// relative to the script in the header
	context->project->SetSubtitlesFilename(filename);

	std::optional<agi::disk_file::Version> version;
	try {
		context->ass->CleanExtradata();
		auto data = Serialize(*context->ass, filename, config::path->Decode("?temp"), encoding);
		if (agi::disk_file::Save(filename, data, version) != agi::disk_file::SaveResult::Saved)
			throw agi::fs::FileSystemUnknownError(from_wx(FileInUseMessage(filename)));
	}
	catch (...) {
		context->project->SetSubtitlesFilename(this->filename);
		throw;
	}

	autosaved_commit_id = saved_commit_id = split_commit_id = commit_id;
	synced = std::make_unique<UndoInfo>(undo_stack.back());
	is_copy = false;
	SetFileName(filename);
	sync->SetFile(filename, version, true);
	FileSave();
}

void SubsController::SaveOpenFile() {
	if (sync->Active()) return sync->Save();

	auto expected = sync->GetVersion();
	if (!expected) return Save(filename);

	context->project->SetSubtitlesFilename(filename);
	context->ass->CleanExtradata();
	auto data = Serialize(*context->ass, filename, config::path->Decode("?temp"));
	for (;;) {
		auto result = agi::disk_file::Save(filename, data, expected);
		if (result == agi::disk_file::SaveResult::Saved) break;
		if (result == agi::disk_file::SaveResult::Busy)
			throw agi::fs::FileSystemUnknownError(from_wx(FileInUseMessage(filename)));

		auto contents = agi::disk_file::Read(filename);
		if (!contents) {
			// Create the file again if it was deleted
			expected.reset();
			continue;
		}
		if (contents->version.SameContents(*expected)) {
			expected = contents->version;
			continue;
		}

		wxMessageDialog dialog(context->parent,
			fmt_tl("\"%s\" has changed on disk since you opened or last saved it. The version you don't keep can be restored from the File menu.", filename.filename()),
			_("File changed on disk"), wxYES_NO | wxCANCEL | wxICON_WARNING | wxCENTRE);
		dialog.SetYesNoCancelLabels(_("Overwrite"), _("Load from Disk"), _("Cancel"));
		int answer = dialog.ShowModal();
		if (answer == wxID_YES) {
			if (!contents->data.empty())
				KeepDiskVersion(AutosaveFolder(), filename, contents->data);
			expected = contents->version;
		}
		else if (answer == wxID_NO) {
			if (!LoadFromDisk(contents->data, true))
				throw agi::InvalidInputException(from_wx(fmt_tl("\"%s\" is empty or not a valid script.", filename.filename())));
			sync->SetFile(filename, contents->version, true);
			return;
		}
		else
			return;
	}

	autosaved_commit_id = commit_id;
	sync->SetFile(filename, expected, true);
	OnSaved({commit_id, undo_stack.back().ToFile()}, true);
}

bool SubsController::IsOpenFile(agi::fs::path const& file) const {
	if (!sync->GetVersion()) return false;
	std::error_code ec;
	return file == filename || std::filesystem::equivalent(file, filename, ec);
}

void SubsController::SaveRecovered(agi::fs::path const& file) {
	StopSync();
	context->project->SetSubtitlesFilename(file);
	SubtitleFormat::GetWriter(file)->WriteFile(context->ass.get(), file, 0);
}

void SubsController::StopSync() {
	sync->Stop();
}

void SubsController::Close() {
	undo_stack.clear();
	redo_stack.clear();
	autosaved_commit_id = saved_commit_id = split_commit_id = commit_id + 1;
	filename.clear();
	is_copy = edited = ever_edited = false;
	sync->SetFile("", {});
	AssFile blank;
	blank.swap(*context->ass);
	context->ass->LoadDefault(true, OPT_GET("Subtitle Format/ASS/Default Style Catalog")->GetString());
	context->ass->Commit("", AssFile::COMMIT_NEW);
	FileOpen(filename);
}

int SubsController::TryToClose(bool allow_cancel) {
	bool active = sync->Active();
	if (active) {
		switch (sync->Finish(allow_cancel)) {
			case DiskSync::Result::Cancelled:
				return wxCANCEL;
			case DiskSync::Result::Saved:
				// Another program could still replace the last version
				if (ever_edited && !KeepVersion(undo_stack.back(), true) && allow_cancel)
					return wxCANCEL;
				if ((sync->HasSaved() || GetMedia() != opened_media) && !sync->SaveProperties(allow_cancel))
					return wxCANCEL;
				return wxYES;
			case DiskSync::Result::Changed:
				if (!KeepVersion(undo_stack.back(), true) && allow_cancel)
					return wxCANCEL;
				wxMessageBox(fmt_tl("\"%s\" was changed on disk before your last edits were saved. Your version was kept and can be restored from the File menu.", filename.filename()),
					_("File changed on disk"), wxOK | wxICON_INFORMATION | wxCENTER, context->parent);
				return wxYES;
			case DiskSync::Result::Failed:
				break;
		}
	}
	else if (!IsModified())
		return wxYES;

	int flags = wxYES_NO;
	if (allow_cancel)
		flags |= wxCANCEL;
	int result = wxMessageBox(fmt_tl("Do you want to save changes to %s?", Filename()), _("Unsaved changes"), flags, context->parent);
	if (result == wxYES) {
		if (active && CanSave()) {
			switch (sync->Finish(allow_cancel, true)) {
				case DiskSync::Result::Saved:
					return wxYES;
				case DiskSync::Result::Changed:
					// Changed again since asking, so ask again
					return TryToClose(allow_cancel);
				case DiskSync::Result::Failed:
					wxMessageBox(sync->GetError().empty() ? FileInUseMessage(filename) : sync->GetError(),
						_("Error"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
					break;
				case DiskSync::Result::Cancelled:
					break;
			}
			return wxCANCEL;
		}

		closing = true;
		copy_failed = false;
		cmd::call("subtitle/save", context);
		closing = false;
		// If it fails saving, return cancel anyway
		return IsModified() || copy_failed ? wxCANCEL : wxYES;
	}
	if (result == wxNO && active && !KeepVersion(undo_stack.back(), true) && allow_cancel)
		return wxCANCEL;
	return result;
}

SubsController::Snapshot SubsController::TakeSnapshot() {
	context->project->SetSubtitlesFilename(filename);
	auto const& version = undo_stack.back();
	Snapshot snapshot{version.commit_id, version.ToFile()};
	snapshot.file->Properties = context->ass->Properties;
	return snapshot;
}

void SubsController::OnSaved(Snapshot const& snapshot, bool explicitly) {
	saved_commit_id = snapshot.commit_id;
	if (explicitly) split_commit_id = commit_id;
	synced = std::make_unique<UndoInfo>(*snapshot.file, wxString(), snapshot.commit_id);
	FileSave();
}

agi::fs::path SubsController::AutosaveFolder() const {
	auto folder = context->path->Decode(OPT_GET("Path/Auto/Save")->GetString());
	return folder.empty() ? filename.parent_path() : folder;
}

void SubsController::KeepDiskVersion(agi::fs::path const& folder, agi::fs::path const& script, std::string const& data) {
	auto path = replaced_versions::Create(folder, script, true, script.extension().string());
	try {
		write_file(path, data);
	}
	catch (...) {
		std::error_code ec;
		std::filesystem::remove(path, ec);
		throw;
	}
}

bool SubsController::KeepVersion(UndoInfo const& version, bool wait) {
	if (filename.empty()) return true;

	auto file = version.ToFile();
	file->Properties = context->ass->Properties;
	auto error = std::make_shared<wxString>();
	auto write = [=, this, id = version.commit_id, from_disk = version.from_disk, folder = AutosaveFolder(), script = filename] {
		if (kept_versions.count(id)) return;
		try {
			auto path = replaced_versions::Create(folder, script, from_disk, ".ass");
			try {
				SubtitleFormat::GetWriter(path)->WriteFile(file.get(), path, 0);
			}
			catch (...) {
				std::error_code ec;
				std::filesystem::remove(path, ec);
				throw;
			}
			kept_versions.insert(id);
		}
		catch (agi::Exception const& e) { *error = to_wx(e.GetMessage()); }
		catch (std::exception const& e) { *error = to_wx(e.what()); }
	};

	auto message = [=] { return fmt_tl("Could not keep a copy of the replaced version: %s", *error); };
	if (wait) {
		autosave_queue->Sync(write);
		if (error->empty()) return true;
		wxMessageBox(message(), _("Error"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
		return false;
	}

	autosave_queue->Async([=, controller = std::weak_ptr<bool>(alive), frame = context->frame] {
		write();
		if (error->empty()) return;
		agi::dispatch::Main().Async([=] {
			if (!controller.expired()) frame->StatusTimeout(message());
		});
	});
	return true;
}

bool SubsController::Parse(std::string const& data, agi::fs::path const& name, AssFile& file) const {
	try {
		TempFile temp(config::path->Decode("?temp"), name);
		write_file(temp.path, data);
		auto encoding = agi::charset::Detect(temp.path);
		if (encoding.empty()) encoding = charset;
		if (encoding == "binary") return false;

		SubtitleFormat::GetReader(temp.path, encoding.c_str())->ReadFile(&file, temp.path, context->project->Timecodes(), encoding.c_str());
	}
	catch (agi::Exception const&) { return false; }
	catch (std::exception const&) { return false; }

	// Most likely it's only partially written
	if (file.Events.empty()) return false;

	if (file.Styles.empty())
		file.Styles.push_back(*new AssStyle);
	return true;
}

bool SubsController::CanLoad(std::string const& data) const {
	AssFile file;
	return Parse(data, filename, file);
}

bool SubsController::ReplaceContents(AssFile& file, wxString const& description, bool from_disk) {
	// Keep data of lines which were cut and may be pasted later
	std::unordered_set<uint32_t> ids;
	for (auto const& entry : file.Extradata)
		ids.insert(entry.id);
	for (auto const& entry : context->ass->Extradata) {
		if (!ids.count(entry.id))
			file.Extradata.push_back(entry);
	}
	std::sort(file.Extradata.begin(), file.Extradata.end(), [](auto const& a, auto const& b) { return a.id < b.id; });

	UndoInfo version(file, description, next_commit_id);
	version.from_disk = from_disk;
	if (version.IsSame(undo_stack.back())) return false;
	version.MatchLines(context, from_disk && synced ? synced->events : undo_stack.back().events);

	if (edited || (!from_disk && undo_stack.back().from_disk))
		copy_failed = !KeepVersion(undo_stack.back(), closing);

	// Several changes on disk in a row are a single step
	bool replace_step = from_disk && !edited && redo_stack.empty() && undo_stack.size() > 1 && undo_stack.back().from_disk;
	while (!redo_stack.empty())
		undo_stack.splice(undo_stack.end(), redo_stack, std::prev(redo_stack.end()));
	if (replace_step)
		undo_stack.pop_back();

	undo_stack.push_back(std::move(version));
	TrimUndoStack();
	if (from_disk) {
		saved_commit_id = next_commit_id;
		synced = std::make_unique<UndoInfo>(undo_stack.back());
		edited = false;
	}
	++next_commit_id;
	ApplyLastStep();
	return true;
}

bool SubsController::LoadFromDisk(std::string const& data, bool discard_edits) {
	AssFile file;
	if (!Parse(data, filename, file)) return false;

	// Don't lose unsaved edits if only things like the line endings or the
	// project data changed
	if (!discard_edits && synced && UndoInfo(file, wxString(), 0).IsSame(*synced)) return true;

	bool kept = edited;
	if (ReplaceContents(file, _("reload from disk"), true)) {
		context->frame->StatusTimeout(kept
			? _("Loaded changes from disk. To get your version back, undo or use File > Restore Replaced Version.")
			: _("Loaded changes from disk."));
	}
	else if (IsModified()) {
		saved_commit_id = commit_id;
		synced = std::make_unique<UndoInfo>(undo_stack.back());
		FileSave();
	}
	return true;
}

void SubsController::Reload() {
	sync->Reload();
}

void SubsController::Restore(agi::fs::path const& path) {
	auto contents = agi::disk_file::Read(path);
	if (!contents) throw agi::fs::FileNotFound(path);
	AssFile file;
	if (!Parse(contents->data, path, file))
		throw agi::InvalidInputException("\"" + path.string() + "\" is empty or not a valid script.");
	if (ReplaceContents(file, _("restore replaced version"), false))
		OnEdit();
}

void SubsController::AutoSave() {
	if (commit_id == autosaved_commit_id)
		return;

	auto directory = AutosaveFolder();

	auto name = filename.filename();
	if (name.empty())
		name = from_wx(_("Untitled"));

	autosaved_commit_id = commit_id;
	auto frame = context->frame;
	auto subs_copy = new AssFile(*context->ass);
	autosave_queue->Async([subs_copy, name, directory, frame] {
		wxString msg;
		std::unique_ptr<AssFile> subs(subs_copy);

		try {
			agi::fs::CreateDirectory(directory);
			auto path = directory /  agi::format("%s.%s.AUTOSAVE.ass", name.string(),
			                                     agi::util::strftime("%Y-%m-%d-%H-%M-%S"));
			SubtitleFormat::GetWriter(path)->WriteFile(subs.get(), path, 0);
			msg = fmt_tl("File backup saved as \"%s\".", path);
		}
		catch (const agi::Exception& err) {
			msg = _("Exception when attempting to autosave file: ") + to_wx(err.GetMessage());
		}
		catch (...) {
			msg = _("Unhandled exception when attempting to autosave file.");
		}

		agi::dispatch::Main().Async([frame, msg] {
			frame->StatusTimeout(msg);
		});
	});
}

bool SubsController::ShowModified() const {
	return IsModified() && (!sync->Active() || sync->ShowModified());
}

bool SubsController::NeedsSave() const {
	return IsModified() || is_copy || (sync->Active() && sync->Paused());
}

bool SubsController::HasFile() const {
	return sync->GetVersion().has_value();
}

bool SubsController::CanSave() const {
	try {
		return SubtitleFormat::GetWriter(filename)->CanSave(context->ass.get());
	}
	catch (...) {
		return false;
	}
}

void SubsController::SetFileName(agi::fs::path const& path) {
	filename = path;
	context->path->SetToken("?script", path.parent_path());
	config::mru->Add("Subtitle", path);
	OPT_SET("Path/Last/Subtitles")->SetString(filename.parent_path().string());
}

void SubsController::OnEdit() {
	edited = ever_edited = true;
	sync->OnEdit();
}

void SubsController::TrimUndoStack() {
	int depth = std::max<int>(OPT_GET("Limits/Undo Levels")->GetInt(), 2);
	while ((int)undo_stack.size() > depth)
		undo_stack.pop_front();
}

void SubsController::OnCommit(AssFileCommit c) {
	if (c.message.empty() && !undo_stack.empty()) return;
	if (!undo_stack.empty()) OnEdit();

	commit_id = next_commit_id++;
	// Allow coalescing only if it's the last change and the user has not saved
	// the file since the last change
	if (commit_id == *c.commit_id+1 && redo_stack.empty() && split_commit_id+1 != commit_id) {
		// If only one line changed just modify it instead of copying the file
		if (c.single_line && c.single_line->Group() == AssEntryGroup::DIALOGUE) {
			for (auto& diag : undo_stack.back().events) {
				if (diag.Id == c.single_line->Id) {
					diag = *c.single_line;
					break;
				}
			}
			undo_stack.back().commit_id = commit_id;
			*c.commit_id = commit_id;
			return;
		}

		undo_stack.pop_back();
	}

	// Make sure the file has at least one style and one dialogue line
	if (context->ass->Styles.empty())
		context->ass->Styles.push_back(*new AssStyle);
	if (context->ass->Events.empty()) {
		context->ass->Events.push_back(*new AssDialogue);
		context->ass->Events.back().Row = 0;
	}

	redo_stack.clear();

	undo_stack.emplace_back(context, c.message, commit_id);
	TrimUndoStack();

	*c.commit_id = commit_id;
}

void SubsController::OnActiveLineChanged() {
	if (!undo_stack.empty())
		undo_stack.back().UpdateActiveLine(context);
}

void SubsController::OnSelectionChanged() {
	if (!undo_stack.empty())
		undo_stack.back().UpdateSelection(context);
}

void SubsController::OnTextSelectionChanged() {
	if (!undo_stack.empty())
		undo_stack.back().UpdateTextSelection(context);
}

void SubsController::Undo() {
	if (undo_stack.size() <= 1) return;

	// This removes the changes from the file at the next save, and from the
	// redo stack at the next edit
	bool undo_reload = undo_stack.back().from_disk;
	if (undo_reload)
		KeepVersion(undo_stack.back(), false);

	redo_stack.splice(redo_stack.end(), undo_stack, std::prev(undo_stack.end()));
	ApplyLastStep();
	OnEdit();

	if (undo_reload)
		context->frame->StatusTimeout(_("Undid changes loaded from disk. Redo to restore them."));
}

void SubsController::Redo() {
	if (redo_stack.empty()) return;
	undo_stack.splice(undo_stack.end(), redo_stack, std::prev(redo_stack.end()));
	ApplyLastStep();
	OnEdit();
}

void SubsController::ApplyLastStep() {
	commit_id = undo_stack.back().commit_id;
	++next_commit_id; // Don't let later edits join an existing undo step

	text_selection_connection.Block();
	applying = true;
	undo_stack.back().Apply(context);
	applying = false;
	text_selection_connection.Unblock();
}

wxString SubsController::GetUndoDescription() const {
	return IsUndoStackEmpty() ? wxString() : undo_stack.back().undo_description;
}

wxString SubsController::GetRedoDescription() const {
	return IsRedoStackEmpty() ? wxString() : redo_stack.back().undo_description;
}

agi::fs::path SubsController::Filename() const {
	if (!filename.empty()) return filename;

	// Apple HIG says "untitled" should not be capitalised
#ifndef __WXMAC__
	return from_wx(_("Untitled"));
#else
	return from_wx(_("untitled"));
#endif
}
