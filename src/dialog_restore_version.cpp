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

/// @file dialog_restore_version.cpp
/// @brief Window for going back to a version of the open script which was replaced

#include "compat.h"
#include "dialogs.h"
#include "format.h"
#include "include/aegisub/context.h"
#include "main.h"
#include "project.h"
#include "replaced_versions.h"
#include "subs_controller.h"

#include <libaegisub/format_path.h>

#include <vector>
#include <wx/button.h>
#include <wx/dialog.h>
#include <wx/listbox.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>

void ShowRestoreVersionDialog(agi::Context *c) {
	auto script = c->subsController->Filename();
	auto versions = replaced_versions::List(c->subsController->AutosaveFolder(), script);

	wxDialog d(c->parent, -1, _("Restore Replaced Version"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

	auto list = new wxListBox(&d, -1, wxDefaultPosition, d.FromDIP(wxSize(420, 180)));
	for (auto const& version : versions) {
		list->Append(version.date.Format("%d %b %Y %H:%M:%S") + "    " +
			(version.from_disk ? _("Version on disk") : _("Aegisub's version")));
	}

	auto restore = new wxButton(&d, wxID_OK, _("&Restore"));
	auto open = new wxButton(&d, wxID_OPEN, _("&Open in New Window"));
	auto buttons = new wxBoxSizer(wxHORIZONTAL);
	buttons->Add(restore, wxSizerFlags().Border(wxRIGHT));
	buttons->Add(open, wxSizerFlags().Border(wxRIGHT));
	buttons->Add(new wxButton(&d, wxID_CANCEL));

	auto sizer = new wxBoxSizer(wxVERTICAL);
	sizer->Add(new wxStaticText(&d, -1, fmt_tl("Versions of \"%s\" that were replaced:", script.filename())), wxSizerFlags().Border());
	sizer->Add(list, wxSizerFlags(1).Expand().Border(wxLEFT | wxRIGHT));
	sizer->Add(new wxStaticText(&d, -1, _("Restoring replaces the open script, including changes made since then. You can undo it.")), wxSizerFlags().Border());
	sizer->Add(buttons, wxSizerFlags().Right().Border(wxLEFT | wxRIGHT | wxBOTTOM));

	if (versions.empty()) {
		restore->Disable();
		open->Disable();
	}
	else
		list->SetSelection(0);
	restore->SetDefault();

	open->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { d.EndModal(wxID_OPEN); });
	list->Bind(wxEVT_LISTBOX_DCLICK, [&](wxCommandEvent&) { d.EndModal(wxID_OK); });

	d.SetSizerAndFit(sizer);
	d.CenterOnParent();

	int result = d.ShowModal();
	int selection = list->GetSelection();
	if (result == wxID_CANCEL || selection < 0) return;

	auto const& path = versions[selection].path;
	if (result == wxID_OPEN) {
		wxGetApp().NewProjectContext().project->LoadSubtitles(path, "", false, true);
		return;
	}

	try {
		c->subsController->Restore(path);
	}
	catch (agi::Exception const& e) {
		wxMessageBox(to_wx(e.GetMessage()), _("Error"), wxOK | wxICON_ERROR | wxCENTER, c->parent);
	}
}
