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

#include "disk_sync.h"

#include "compat.h"
#include "dialog_progress.h"
#include "dialog_translation.h"
#include "format.h"
#include "frame_main.h"
#include "include/aegisub/context.h"
#include "include/aegisub/menu.h"
#include "options.h"
#include "replaced_versions.h"
#include "subs_controller.h"

#include <libaegisub/format_path.h>
#include <libaegisub/path.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>
#include <wx/button.h>
#include <wx/dialog.h>
#include <wx/modalhook.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

using namespace agi::disk_file;
using namespace std::chrono_literals;

namespace {
const auto check_interval = 250ms;
const auto save_delay = 250ms;
const auto max_save_delay = 2s;
/// Save sooner while another program is also changing the file, as each change
/// from it replaces what hasn't been saved yet
const auto max_shared_save_delay = 500ms;
const auto shared_duration = 30s;
/// How long to leave the file alone after another program changed it, as
/// programs which write slowly may only have paused
#ifdef _WIN32
// Files can't be replaced while they're open, so this only has to be long
// enough for programs which write several times
const auto change_delay = 500ms;
#else
const auto change_delay = 2s;
#endif
/// How long the file has to be gone, as some programs delete it before they
/// write the new version
const auto missing_delay = 2s;
const auto min_retry_delay = 500ms;
const auto max_retry_delay = 30s;

/// Keeps track of the open modal dialogs
class ModalDialogs final : public wxModalDialogHook {
	std::vector<wxDialog *> dialogs;

	int Enter(wxDialog *dialog) override {
		dialogs.push_back(dialog);
		return wxID_NONE;
	}

	void Exit(wxDialog *dialog) override {
		auto it = std::find(dialogs.rbegin(), dialogs.rend(), dialog);
		if (it != dialogs.rend())
			dialogs.erase(std::next(it).base());
	}

public:
	/// Get the first dialog which lines can't be replaced under
	wxDialog *GetBlocking() const {
		for (auto dialog : dialogs) {
			// Used to edit lines, so it has to handle changes to them anyway
			if (!dynamic_cast<DialogTranslation *>(dialog))
				return dialog;
		}
		return nullptr;
	}

	static ModalDialogs& Get() {
		// Never destroyed, as dialogs can still be open at exit
		static auto instance = [] {
			auto dialogs = new ModalDialogs;
			dialogs->Register();
			return dialogs;
		}();
		return *instance;
	}
};

/// Replace a file which can't be loaded or is missing
SaveResult force_save(agi::fs::path const& path, std::string const& data, std::optional<Version> const& expected, std::optional<Version>& version, agi::fs::path const& copy_folder, std::function<bool()> const& abandoned) {
	auto current = Read(path);
	if (current.has_value() != expected.has_value() || (current && !current->version.SameContents(*expected)))
		return SaveResult::Changed;

	version.reset();
	if (current) {
		if (!current->data.empty())
			SubsController::KeepDiskVersion(copy_folder, path, current->data);
		version = current->version;
	}
	return agi::disk_file::Save(path, data, version, abandoned);
}

wxString quoted_name(agi::fs::path const& path) {
	return "\"" + path.filename().wstring() + "\"";
}
}

struct DiskSync::Job {
	enum Type { CHECK, READ, SAVE };

	Type type;
	Clock::time_point start = Clock::now();
	std::atomic<bool> abandoned{false};

	std::mutex mutex;
	std::condition_variable changed;
	bool done = false;
	/// Held while using things which don't exist anymore after exiting
	std::mutex serializing;

	/// Read because the user asked for it
	bool reload = false;
	/// Saved because the user asked for it
	bool requested = false;
	SubsController::Snapshot snapshot;
	std::optional<Version> version;

	// Results
	Clock::duration duration{};
	std::optional<Stamp> stamp;
	std::optional<Contents> contents;
	SaveResult result = SaveResult::Busy;
	std::string error;
};

DiskSync::DiskSync(agi::Context *c)
: c(c)
, option_connection(OPT_SUB("App/Auto/Save on Every Change", &DiskSync::OnOptionChanged, this))
{
	ModalDialogs::Get();
	timer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Tick(); });
	Reset();
}

DiskSync::~DiskSync() {
	Abandon();
}

bool DiskSync::Active() const {
	return base && OPT_GET("App/Auto/Save on Every Change")->GetBool() &&
		(agi::fs::HasExtension(path, "ass") || agi::fs::HasExtension(path, "ssa") || agi::fs::HasExtension(path, "srt"));
}

void DiskSync::Reset() {
	pending.reset();
	rejected.reset();
	seen.reset();
	missing_since.reset();
	first_edit.reset();
	read_again.reset();
	last_load.reset();
	problem = Problem::None;
	retry_delay = min_retry_delay;
	last_edit = next_check = next_save = Clock::time_point{};
	save_requested = reload_requested = false;
}

void DiskSync::SetFile(agi::fs::path const& path, std::optional<Version> version, bool saved) {
	Abandon();
	Reset();
	this->path = path;
	base = std::move(version);
	has_saved = saved;
	Schedule();
	UpdateStatus();
}

void DiskSync::Stop() {
	// Must not wait for the job, as this is also used after a crash
	finishing = true;
	if (job) job->abandoned = true;
}

void DiskSync::OnOptionChanged() {
	bool reload = reload_requested;
	Reset();
	reload_requested = reload;
	save_requested = Active();
	Schedule();
	UpdateStatus();
}

void DiskSync::Schedule() {
	if (job)
		timer.StartOnce(30);
	else if (Active() || reload_requested || pending)
		timer.StartOnce(250);
	else
		timer.Stop();
}

void DiskSync::OnEdit() {
	last_edit = Clock::now();
	if (!first_edit) first_edit = last_edit;
}

void DiskSync::Save() {
	save_requested = true;
	Tick();
}

void DiskSync::Reload() {
	reload_requested = true;
	Tick();
}

void DiskSync::Tick() {
	if (finishing) return;
	if (Collect()) {
		if (pending) TryLoad();
		StartNext();
	}
	Schedule();
	UpdateStatus();
}

void DiskSync::StartNext() {
	if (job || !base) return;
	auto now = Clock::now();

	if (reload_requested) {
		reload_requested = false;
		return StartRead(true);
	}
	if (!Active()) return;

	if (WantsSave(now)) return StartSave();
	save_requested = false;

	if (read_again && now >= *read_again)
		StartRead(false);
	else if (now >= next_check)
		StartCheck();
}

bool DiskSync::WantsSave(Clock::time_point now) const {
	if (pending) return false;
	if (save_requested && Paused()) return true;
	if (!c->subsController->IsModified() || !c->subsController->CanSave()) return false;
	if (save_requested) return true;
	if (Paused() || seen || missing_since || now < next_save) return false;
	bool shared = last_load && now - *last_load < shared_duration;
	return now - last_edit >= save_delay || (first_edit && now - *first_edit >= (shared ? max_shared_save_delay : max_save_delay));
}

template<typename Func>
void DiskSync::Start(int type, Func&& func) {
	if (!job) job = std::make_shared<Job>();
	job->type = static_cast<Job::Type>(type);

	// Not a dispatch queue, as those can't be left behind if the drive never
	// responds. The thread may only touch the job and what's captured by value.
	std::thread([job = this->job, func = std::forward<Func>(func)] {
		auto start = Clock::now();
		try {
			func(*job);
		}
		catch (agi::Exception const& e) { job->error = e.GetMessage(); }
		catch (std::exception const& e) { job->error = e.what(); }
		catch (...) { job->error = "Unknown error"; }

		std::lock_guard<std::mutex> lock(job->mutex);
		job->duration = Clock::now() - start;
		job->done = true;
		job->changed.notify_all();
	}).detach();
}

void DiskSync::StartCheck() {
	Start(Job::CHECK, [path = path](Job& job) { job.stamp = GetStamp(path); });
}

void DiskSync::StartRead(bool reload) {
	read_again.reset();
	job = std::make_shared<Job>();
	job->reload = reload;
	Start(Job::READ, [path = path](Job& job) { job.contents = Read(path); });
}

void DiskSync::StartSave() {
	job = std::make_shared<Job>();
	job->requested = save_requested;
	job->snapshot = c->subsController->TakeSnapshot();
	job->version = base;
	bool force = save_requested && Paused();
	auto expected = problem == Problem::CantLoad ? rejected : std::nullopt;
	save_requested = false;
	first_edit.reset();

	auto temp_folder = config::path->Decode("?temp");
	auto copy_folder = c->subsController->AutosaveFolder();
	Start(Job::SAVE, [=, path = path](Job& job) {
		std::string data;
		{
			std::lock_guard<std::mutex> lock(job.serializing);
			if (job.abandoned) return;
			data = SubsController::Serialize(*job.snapshot.file, path, temp_folder);
		}
		auto abandoned = [&] { return job.abandoned.load(); };
		if (force)
			job.result = force_save(path, data, expected, job.version, copy_folder, abandoned);
		else
			job.result = agi::disk_file::Save(path, data, job.version, abandoned);
	});
}

bool DiskSync::Collect() {
	if (!job) return true;
	{
		std::lock_guard<std::mutex> lock(job->mutex);
		if (!job->done) return false;
	}

	auto done = std::move(job);
	job.reset();
	switch (done->type) {
		case Job::CHECK: OnChecked(*done); break;
		case Job::READ:  OnRead(*done);    break;
		case Job::SAVE:  OnSaved(*done);   break;
	}
	return !job;
}

void DiskSync::OnMissing() {
	auto now = Clock::now();
	seen.reset();
	next_check = now + check_interval;
	if (!missing_since)
		missing_since = now;
	else if (now - *missing_since >= missing_delay) {
		problem = Problem::Missing;
		rejected.reset();
	}
}

void DiskSync::OnUnreachable() {
	next_check = next_save = Clock::now() + retry_delay;
	retry_delay = std::min<Clock::duration>(retry_delay * 2, max_retry_delay);
	seen.reset();
	if (!Paused())
		problem = Problem::CantSave;
}

void DiskSync::OnChecked(Job& job) {
	auto now = Clock::now();
	if (!job.error.empty()) return OnUnreachable();

	next_check = now + std::clamp<Clock::duration>(job.duration * 3, check_interval, max_retry_delay);
	if (!job.stamp) return OnMissing();

	missing_since.reset();
	if (problem == Problem::Missing || (problem == Problem::CantSave && !c->subsController->IsModified())) {
		problem = Problem::None;
		retry_delay = min_retry_delay;
	}

	auto const& known = pending ? pending->version : rejected ? *rejected : *base;
	if (*job.stamp == known.stamp)
		seen.reset();
	else if (seen == job.stamp)
		StartRead(false);
	else {
		// Read it once it stays the same
		seen = job.stamp;
		next_save = std::max(next_save, now + change_delay);
	}
}

void DiskSync::OnRead(Job& job) {
	auto now = Clock::now();
	if (!job.error.empty()) {
		if (job.reload) ShowMessage(to_wx(job.error));
		return OnUnreachable();
	}
	if (!job.contents) {
		if (job.reload)
			ShowMessage(fmt_tl("%s was deleted or moved. Save to create it again.", quoted_name(path)));
		return OnMissing();
	}

	seen.reset();
	missing_since.reset();
	if (problem == Problem::Missing) problem = Problem::None;

	auto& contents = *job.contents;
	if (contents.version.SameContents(*base)) {
		base = contents.version;
		pending.reset();
		rejected.reset();
		if (problem == Problem::CantLoad) problem = Problem::None;
		if (!job.reload) return;
		if (!c->subsController->IsModified())
			return ShowMessage(fmt_tl("%s has not changed on disk.", quoted_name(path)));
	}
	else if (rejected && contents.version.SameContents(*rejected)) {
		rejected = contents.version;
		problem = Problem::CantLoad;
		if (!job.reload) return;
	}
	else {
		// Finds changes which didn't change the time or size
		read_again = now + 2500ms;
	}

	next_save = std::max(next_save, now + change_delay);
	pending = std::move(contents);
	discard_edits = job.reload;
	if (!finishing) TryLoad();
}

void DiskSync::OnSaved(Job& job) {
	auto now = Clock::now();
	if (!first_edit) first_edit = job.start;

	if (!job.error.empty() || job.result == SaveResult::Busy) {
		OnUnreachable();
		error = job.error.empty() ? SubsController::FileInUseMessage(path) : to_wx(job.error);
		if (job.requested && !finishing)
			wxMessageBox(error, _("Error"), wxOK | wxICON_ERROR | wxCENTER, c->parent);
		return;
	}

	switch (job.result) {
		case SaveResult::Changed:
			seen.reset();
			next_check = now;
			next_save = now + change_delay;
			break;

		case SaveResult::Missing:
			OnMissing();
			if (job.requested) {
				problem = Problem::Missing;
				save_requested = true;
			}
			break;

		default:
			if (!base->SameContents(*job.version)) has_saved = true;
			base = job.version;
			rejected.reset();
			seen.reset();
			missing_since.reset();
			problem = Problem::None;
			retry_delay = min_retry_delay;
			// Let other programs use the file if the drive is slow
			next_save = now + (job.duration > 1s ? job.duration : 0s);
			c->subsController->OnSaved(job.snapshot, job.requested);
			if (!c->subsController->IsModified()) first_edit.reset();
			break;
	}
}

void DiskSync::TryLoad() {
	if (ModalDialogs::Get().GetBlocking() || wxWindow::GetCapture() || menu::IsPopupOpen()) return;

	auto contents = std::move(*pending);
	pending.reset();
	if (c->subsController->LoadFromDisk(contents.data, discard_edits)) {
		base = contents.version;
		rejected.reset();
		first_edit.reset();
		last_load = Clock::now();
		problem = Problem::None;
		return;
	}

	if (Active()) {
		rejected = contents.version;
		problem = Problem::CantLoad;
	}
	else
		ShowMessage(fmt_tl("Can't load the changes to %s.", quoted_name(path)));
}

void DiskSync::Abandon() {
	if (!job) return;
	job->abandoned = true;
	{
		// The thread may keep the job, but not the script
		std::lock_guard<std::mutex> lock(job->serializing);
		job->snapshot = {};
	}
	job.reset();
}

bool DiskSync::Wait(bool allow_cancel) {
	auto is_done = [this] { return job->done; };
	{
		std::unique_lock<std::mutex> lock(job->mutex);
		if (job->changed.wait_for(lock, 1s, is_done)) return true;
	}

	wxDialog dialog(c->parent, -1, _("Saving"), wxDefaultPosition, wxDefaultSize, wxCAPTION);
	auto sizer = new wxBoxSizer(wxVERTICAL);
	sizer->Add(new wxStaticText(&dialog, -1, fmt_tl("Saving %s...", quoted_name(path))), wxSizerFlags().Border(wxALL, 15));
	if (allow_cancel)
		sizer->Add(new wxButton(&dialog, wxID_CANCEL), wxSizerFlags().Center().Border(wxLEFT | wxRIGHT | wxBOTTOM, 10));
	dialog.SetSizerAndFit(sizer);
	dialog.CenterOnParent();

	// Don't block shutting down forever
	auto end = allow_cancel ? Clock::time_point::max() : Clock::now() + max_retry_delay;
	wxTimer poll;
	poll.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
		std::lock_guard<std::mutex> lock(job->mutex);
		if ((job->done || Clock::now() >= end) && dialog.IsModal())
			dialog.EndModal(wxID_OK);
	});
	poll.Start(50);
	bool done = dialog.ShowModal() == wxID_OK;
	poll.Stop();
	return done;
}

DiskSync::Result DiskSync::Finish(bool allow_cancel, bool force) {
	auto controller = c->subsController.get();
	finishing = true;
	error.clear();
	auto finish = [&](Result result) {
		finishing = false;
		Schedule();
		UpdateStatus();
		return result;
	};

	// Don't wait for a check of a drive which may not be there
	if (job && job->type != Job::SAVE) Abandon();

	for (int attempts = 0; ; ) {
		if (job) {
			auto done = job;
			if (!Wait(allow_cancel)) return finish(Result::Cancelled);
			if (!Collect()) return finish(Result::Failed);

			if (done->type == Job::READ) {
				if (!done->contents) return finish(Result::Failed);
			}
			else if (done->result == SaveResult::Changed) {
				// Find out if the contents are different or only the time
				StartRead(false);
				continue;
			}
			else if (done->result == SaveResult::Busy && attempts > 0)
				return finish(Result::Failed);
			else if (done->result == SaveResult::Missing) {
				if (!force) return finish(Result::Failed);
				problem = Problem::Missing;
			}
		}

		bool modified = controller->IsModified();
		if (pending && modified)
			return finish(controller->CanLoad(pending->data) ? Result::Changed : Result::Failed);
		if (!modified && !(force && Paused())) return finish(Result::Saved);
		if (!controller->CanSave() || (Paused() && !force) || ++attempts > 4)
			return finish(Result::Failed);

		save_requested = force;
		StartSave();
	}
}

bool DiskSync::SaveProperties(bool allow_cancel) {
	if (!Active() || pending || seen || problem != Problem::None) return true;
	if (job && job->type != Job::SAVE) Abandon();
	if (job) return true;

	finishing = true;
	StartSave();
	bool done = Wait(allow_cancel);
	if (done) Collect();
	finishing = false;
	Schedule();
	return done;
}

bool DiskSync::ShowModified() const {
	return problem != Problem::None || pending || !c->subsController->CanSave() ||
		(job && job->type == Job::SAVE && Clock::now() - job->start >= 1s);
}

void DiskSync::ShowMessage(wxString const& message) {
	c->frame->StatusTimeout(message);
}

wxString DiskSync::Status() const {
	auto name = quoted_name(path);
	if (pending) {
		auto dialog = ModalDialogs::Get().GetBlocking();
		if (dynamic_cast<DialogProgress *>(dialog))
			return fmt_tl("%s has changed on disk. Changes will load when the script finishes.", name);
		if (dialog)
			return fmt_tl("%s has changed on disk. Changes will load when you close this window.", name);
	}
	if (!Active()) return "";

	switch (problem) {
		case Problem::Missing:
			return fmt_tl("%s was deleted or moved. Save to create it again.", name);
		case Problem::CantLoad:
			return fmt_tl("Can't load the changes to %s. Automatic saving is paused. Press Ctrl+S to overwrite the file.", name);
		case Problem::CantSave:
			if (c->subsController->IsModified())
				return fmt_tl("Can't save %s, retrying.", name);
			break;
		case Problem::None:
			if (job && job->type == Job::SAVE && Clock::now() - job->start >= 1s)
				return _("Saving...");
			break;
	}
	return "";
}

void DiskSync::UpdateStatus() {
	auto status = Status();
	if (status != shown_status) {
		shown_status = status;
		c->frame->SetLastingStatus(status);
	}

	bool modified = c->subsController->ShowModified();
	if (modified != shown_modified) {
		shown_modified = modified;
		c->frame->UpdateTitle();
	}
}
